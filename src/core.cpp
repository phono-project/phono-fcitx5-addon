#include "worker.h"
#include "lexicon.h"
#include "presentation.h"
#include <phono_api.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <stdexcept>
#include <utility>

namespace phono_fcitx {
namespace {
void check(phono_status status) {
    if (status != PHONO_OK) {
        throw std::runtime_error(std::string(phono_error_name(status)) + ": " +
                                 phono_last_error_message());
    }
}
struct Free { void operator()(void *p) const { phono_free(p); } };
template <class T> using Buffer = std::unique_ptr<T, Free>;
int cancel(void *p) { return static_cast<std::atomic_bool *>(p)->load() ? 1 : 0; }
struct Generated {
    phono_generate_result value{};
    ~Generated() { phono_generate_result_free(&value); }
};
struct Handles {
    std::shared_ptr<phono_engine> engine;
    std::string engineJson;
    bool supports(const Request &request) const {
        if (engineJson == request.settings.engineJson) return true;
        // Shuangpin supplies exact syllables. It never calls the segmenter,
        // but can keep an already-loaded full-pinyin engine and dictionary.
        if (!request.explicitSyllables) return false;
        auto requested = nlohmann::json::parse(request.settings.engineJson);
        requested["tokenizer"]["use_segmenter"] = true;
        return requested.dump() == engineJson;
    }
    phono_context_manager *manager = nullptr;
    phono_session *session = nullptr;
    ~Handles() {
        phono_session_destroy(session);
        phono_context_manager_destroy(manager);
    }
};
}
struct Core::Impl {
    std::unique_ptr<Handles> handles;
    Settings settings;
    Lexicon *lexicon = nullptr;
    bool attached = false;
};
Core::Core(Lexicon *lexicon) : impl_(std::make_unique<Impl>()) { impl_->lexicon = lexicon; }
Core::~Core() = default;
Result Core::infer(const Request &request) {
    Result result;
    if (request.cancelled->load()) return result;
    if (!impl_->handles || !(request.settings == impl_->settings)) {
        // Build the replacement before releasing the previous working engine.
        auto next = std::make_unique<Handles>();
        const auto &settings = request.settings;
        if (impl_->handles && impl_->settings.model == settings.model &&
            impl_->settings.modelRevision == settings.modelRevision &&
            impl_->handles->supports(request)) {
            next->engine = impl_->handles->engine;
            next->engineJson = impl_->handles->engineJson;
        } else {
            phono_engine *engine = nullptr;
            check(phono_engine_create(settings.model.c_str(), settings.engineJson.c_str(), &engine));
            next->engine.reset(engine, phono_engine_destroy);
            next->engineJson = settings.engineJson;
        }
        check(phono_context_manager_create(next->engine.get(), settings.contextJson.c_str(),
                                           settings.slots, &next->manager));
        check(phono_session_create(next->engine.get(), settings.contextJson.c_str(), &next->session));
        if (request.cancelled->load()) return result;
        impl_->handles = std::move(next);
        impl_->settings = settings;
        impl_->attached = false;
    }
    auto &h = *impl_->handles;
    // Preserve model inference during storage failures. Retry the binding on
    // the next request, without rebuilding the engine or reusing a stale index.
    if (request.settings.useLexicon && impl_->lexicon &&
        (!impl_->attached || impl_->lexicon->failed())) {
        impl_->attached = impl_->lexicon->attach(h.engine.get(), h.session, request.settings.modelRevision);
        if (!impl_->attached) check(phono_session_set_lexicon(h.session, nullptr));
    }
    if (request.cancelled->load()) return result;
    result.beamSize = phono_session_beam_size(h.session);
    std::vector<int32_t> pinyin;
    if (request.explicitSyllables) {
        result.invalid = request.invalid;
        std::vector<ExplicitSyllable> accepted;
        for (const auto &syllable : request.syllables) {
            int32_t id = -1;
            for (const auto &alternative : syllable.alternatives) {
                id = phono_tokenizer_find_pinyin_id_exact(h.engine.get(), alternative.c_str());
                if (id >= 0) { result.segments.push_back(alternative); break; }
            }
            if (id < 0) {
                result.invalid.push_back({syllable.begin, syllable.end, 0,
                    request.pinyin.substr(syllable.begin, syllable.end - syllable.begin)});
            } else {
                pinyin.push_back(id);
                accepted.push_back(syllable);
            }
        }
        for (auto &range : result.invalid)
            range.beforeSyllable = std::count_if(accepted.begin(), accepted.end(),
                [&](const auto &token) { return token.end <= range.begin; });
    } else {
        char *raw = nullptr;
        result.usedSegmentation = true;
        const auto status = phono_engine_segment_pinyin(h.engine.get(),
            nlohmann::json{{"schema_version", "1.0"}, {"input", request.pinyin}}.dump().c_str(), &raw);
        Buffer<char> segmentation(raw);
        if (status == PHONO_PINYIN_LIMIT_EXCEEDED) return result;
        if (status != PHONO_OK && status != PHONO_INVALID_PINYIN) check(status);
        if (!segmentation) return result;
        const auto document = nlohmann::json::parse(segmentation.get());
        result.invalid = invalidFromSegmentation(document);
        result.segments = document.at("segments").get<std::vector<std::string>>();
        pinyin = document.at("pinyin_ids").get<std::vector<int32_t>>();
        if (status == PHONO_INVALID_PINYIN) {
            const auto policy = nlohmann::json::parse(request.settings.engineJson);
            if (policy.value("tokenizer", nlohmann::json::object()).value("segment_mode", "safe") == "strict")
                return result;
        }
    }
    if (request.cancelled->load()) return result;
    // An entirely invalid composition is a frontend literal/deletion choice;
    // it must not enter the generation model with an empty syllable sequence.
    if (pinyin.empty()) {
        if (!result.invalid.empty()) result.candidates.emplace_back();
        return result;
    }
    int32_t *rawIds = nullptr;
    int32_t count = 0;
    check(phono_tokenizer_encode_context(h.engine.get(), request.history.c_str(), &rawIds, &count));
    Buffer<int32_t> ids(rawIds);
    // Pass the same surrounding-text snapshot to both calls. The core owns
    // token limits, BOS, sliding and alignment with previously committed KV.
    int32_t empty = 0;
    const auto *historyData = count ? ids.get() : &empty;
    if (request.cancelled->load()) return result;
    // get_auto finds the best matching committed KV prefix across slots.
    auto *context = phono_context_manager_get_auto(h.manager, historyData, count);
    if (!context) throw std::runtime_error("Cannot obtain a phono context slot");
    // Explicit history is important even for empty documents: no stale context.
    check(phono_session_replace_context(h.session, context, historyData, count));
    Generated generated;
    const auto status = phono_session_generate(h.session, context, pinyin.data(), pinyin.size(),
        nullptr, 0, cancel, request.cancelled.get(), &generated.value);
    if (status == PHONO_CANCELLED || status == PHONO_NO_CANDIDATES ||
        status == PHONO_PINYIN_LIMIT_EXCEEDED) return result;
    check(status);
    if (request.cancelled->load()) return result;
    for (int i = 0; i < generated.value.beam_count; ++i) {
        if (generated.value.beams[i].decoded && *generated.value.beams[i].decoded)
            result.candidates.emplace_back(generated.value.beams[i].decoded);
    }
    return result;
}
} // namespace phono_fcitx
