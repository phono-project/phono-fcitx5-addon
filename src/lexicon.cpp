#include "lexicon.h"
#include <algorithm>
#include <nlohmann/json.hpp>

namespace phono_fcitx {
namespace {
void require(phono_status status) {
    if (status != PHONO_OK) throw std::runtime_error(phono_error_name(status));
}
std::string readingForCore(std::string value) {
    std::replace(value.begin(), value.end(), '\'', ' ');
    return value;
}
bool valid(const std::string &word, const std::string &reading) {
    return !word.empty() && word.find_first_of("\t\r\n\0", 0, 4) == word.npos &&
        !reading.empty() && reading.front() != ' ' && reading.back() != ' ' &&
        reading.find("  ") == reading.npos && reading.find_first_not_of(" abcdefghijklmnopqrstuvwxyz") == reading.npos;
}
}

Lexicon::~Lexicon() { stop(); }

void Lexicon::open(const std::filesystem::path &path, Frequencies &words) {
    std::filesystem::create_directories(path.parent_path());
    const bool migrate = !std::filesystem::exists(path) && !words.empty();
    // Publish the migrated file only after the whole import commits. An empty
    // existing database is authoritative, including after deleting the last word.
    auto source = migrate ? std::filesystem::path(path.string() + ".import") : path;
    decltype(db_) opened(nullptr, phono_lexicon_destroy);
    auto openFile = [&](const auto &file) {
        phono_lexicon *handle = nullptr;
        require(phono_lexicon_open(file.c_str(), &handle));
        opened.reset(handle);
    };
    if (migrate) std::filesystem::remove(source);
    openFile(source);
    if (migrate) {
        std::vector<std::pair<std::string, std::string>> keys;
        std::vector<phono_lexicon_change> batch;
        keys.reserve(words.size());
        for (const auto &[key, count] : words) {
            const auto sep = key.find('\t');
            if (sep == key.npos || count <= 0) continue;
            const auto &[word, reading] = keys.emplace_back(key.substr(sep + 1), readingForCore(key.substr(0, sep)));
            if (valid(word, reading))
                batch.push_back({word.c_str(), reading.c_str(), PHONO_LEXICON_SET, count});
        }
        if (!batch.empty()) require(phono_lexicon_apply(opened.get(), batch.data(), batch.size()));
        opened.reset();
        std::filesystem::rename(source, path);
        openFile(path);
    }
    words.clear();
    int64_t cursor = 0;
    for (;;) {
        char *raw = nullptr;
        require(phono_lexicon_list_json(opened.get(), cursor, 512, &raw));
        std::unique_ptr<char, decltype(&phono_free)> buffer(raw, phono_free);
        auto page = nlohmann::json::parse(raw);
        for (const auto &row : page) {
            cursor = row.at("id");
            auto reading = row.at("reading").get<std::string>();
            const auto word = row.at("surface").get<std::string>();
            if (!valid(word, reading)) continue;
            std::replace(reading.begin(), reading.end(), ' ', '\'');
            words[reading + "\t" + word] = row.at("frequency");
        }
        if (page.size() < 512) break;
    }
    db_ = std::move(opened);
}

bool Lexicon::change(const std::string &pinyin, const std::string &word, int64_t count) {
    const auto reading = readingForCore(pinyin);
    if (!db_ || !valid(word, reading)) return false;
    phono_lexicon_change change{word.c_str(), reading.c_str(), count ? PHONO_LEXICON_SET : PHONO_LEXICON_REMOVE, count};
    if (phono_lexicon_apply(db_.get(), &change, 1) != PHONO_OK) return false;
    schedule();
    return true;
}

void Lexicon::schedule() {
    std::lock_guard lock(mutex_);
    pending_ = true;
    wake_.notify_one();
}
void Lexicon::pause(bool value) {
    paused_ = value;
    if (!value) schedule();
}
void Lexicon::stop() {
    if (!thread_.joinable()) return;
    stopping_ = true;
    schedule();
    thread_.join();
}
void Lexicon::invalidateModel() {
    std::lock_guard lock(mutex_);
    ++revision_;
    progress_ = {};
    failed_ = false;
    wake_.notify_one();
}
bool Lexicon::attach(phono_engine *engine, phono_session *session, uint64_t revision) {
    if (!db_ || revision != revision_) return false;
    // The SDK checks both encoding identity and maximum word length. Reuse
    // the running index when only the decoder or segmentation mode changed.
    if (thread_.joinable() && boundRevision_ == revision && !failed_ &&
        phono_session_set_lexicon(session, db_.get()) == PHONO_OK) return true;
    stop();
    if (revision != revision_) return false;
    if (phono_lexicon_bind_model(db_.get(), engine) != PHONO_OK ||
        phono_session_set_lexicon(session, db_.get()) != PHONO_OK) {
        std::lock_guard lock(mutex_);
        if (revision == revision_) failed_ = true;
        return false;
    }
    {
        std::lock_guard lock(mutex_);
        if (revision != revision_) return false;
        progress_ = {};
        failed_ = false;
        boundRevision_ = revision;
    }
    stopping_ = false;
    schedule();
    thread_ = std::thread(&Lexicon::encode, this, revision);
    return true;
}
phono_lexicon_progress Lexicon::progress() const {
    std::lock_guard lock(mutex_);
    return progress_;
}
void Lexicon::encode(uint64_t revision) {
    struct Task { Lexicon &owner; uint64_t revision; } task{*this, revision};
    auto progress = [](const phono_lexicon_progress *p, void *data) {
        auto &task = *static_cast<Task *>(data);
        auto &self = task.owner;
        std::lock_guard lock(self.mutex_);
        if (task.revision == self.revision_) self.progress_ = *p;
    };
    auto cancel = [](void *data) -> int {
        auto &task = *static_cast<Task *>(data);
        auto &self = task.owner;
        return self.stopping_ || self.paused_ || task.revision != self.revision_;
    };
    std::unique_lock lock(mutex_);
    for (;;) {
        wake_.wait(lock, [&] { return stopping_ || revision != revision_ || (pending_ && !paused_); });
        if (stopping_ || revision != revision_) return;
        pending_ = false;
        lock.unlock();
        auto status = phono_lexicon_encode_pending(db_.get(), 64, progress, cancel, &task);
        lock.lock();
        if (revision == revision_) failed_ = status != PHONO_OK && status != PHONO_CANCELLED;
    }
}
} // namespace phono_fcitx
