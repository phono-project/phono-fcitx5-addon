#pragma once
#include <phono_api.h>
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

namespace phono_fcitx {
using Frequencies = std::map<std::string, int64_t>;

// One owner per addon. The UI owns libime and the frequency cache. The inference
// worker serializes model changes. Only the encoder thread runs encode_pending.
class Lexicon {
public:
    ~Lexicon();
    void open(const std::filesystem::path &, Frequencies &);
    bool change(const std::string &reading, const std::string &word, int64_t frequency);
    // Changing the configured package immediately retires the previous encoder.
    void invalidateModel();
    uint64_t revision() const { return revision_.load(); }
    bool attach(phono_engine *, phono_session *, uint64_t revision);
    void pause(bool);
    phono_lexicon_progress progress() const;
    bool failed() const { return failed_; }
    bool available() const { return bool(db_); }
private:
    void stop();
    void encode(uint64_t revision);
    void schedule();
    std::unique_ptr<phono_lexicon, decltype(&phono_lexicon_destroy)> db_{nullptr, phono_lexicon_destroy};
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    phono_lexicon_progress progress_{};
    bool pending_ = false;
    std::atomic_bool stopping_{false}, paused_{false}, failed_{false};
    std::atomic<uint64_t> revision_{0};
    uint64_t boundRevision_ = 0; // inference thread only
    std::thread thread_;
};
} // namespace phono_fcitx
