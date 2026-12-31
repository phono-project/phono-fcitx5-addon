#include "addon.h"
#include "presentation.h"
#include "candidate_groups.h"
#include "shuangpin.h"
#include "punctuation_api.h"
#include "fdstream.h"
#include <fcitx-config/iniparser.h>
#include <fcitx-utils/capabilityflags.h>
#include <fcitx-utils/eventdispatcher.h>
#include <fcitx-utils/fs.h>
#include <fcitx-utils/charutils.h>
#if __has_include(<fcitx-utils/standardpaths.h>)
#include <fcitx-utils/standardpaths.h>
#else
#include <fcitx-utils/standardpath.h>
#include <fcntl.h>
#endif
#include <fcitx-utils/utf8.h>
#include <fcitx/addonfactory.h>
#include <fcitx/addonmanager.h>
#include <fcitx/candidatelist.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputpanel.h>
#include <fcitx/instance.h>
#include <fcitx/statusarea.h>
#include <fcitx/userinterfacemanager.h>
#include <libime/core/languagemodel.h>
#include <libime/core/userlanguagemodel.h>
#include <libime/pinyin/pinyindictionary.h>
#include <libime/pinyin/pinyinencoder.h>
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <filesystem>

namespace phono_fcitx {
using namespace fcitx;
namespace {
FCITX_DEFINE_LOG_CATEGORY(contextLog, "phono-context")
auto openUserData(const std::string &name) {
#if __has_include(<fcitx-utils/standardpaths.h>)
    return StandardPaths::global().open(StandardPathsType::PkgData, name, StandardPathsMode::User);
#else
    return StandardPath::global().openUser(StandardPath::Type::PkgData, name, O_RDONLY);
#endif
}
std::filesystem::path userDatabase() {
#if __has_include(<fcitx-utils/standardpaths.h>)
    auto dir = StandardPaths::global().userDirectory(StandardPathsType::PkgData);
#else
    std::filesystem::path dir = StandardPath::global().userDirectory(StandardPath::Type::PkgData);
#endif
    if (dir.empty()) throw std::runtime_error("No user data directory");
    return dir / "phono/user.sqlite3";
}
class Word : public CandidateWord {
public:
    Word(Engine *engine, const State &state, Action action, Text text,
         bool blockMouseSelection)
        : CandidateWord(std::move(text)), engine_(engine), page_(state.page),
          generation_(state.generation), action_(std::move(action)),
          blockMouseSelection_(blockMouseSelection) {}
    void select(InputContext *ic) const override {
        if (blockMouseSelection_) return;
        activate(ic);
    }
    void selectFromKeyboard(InputContext *ic) const { activate(ic); }
    bool forget(InputContext *ic) const {
        if (action_.userKey.empty()) return false;
        if (current(ic)) engine_->forget(ic, generation_, action_.userKey);
        return true; // A stale or failed forget must never edit the raw input.
    }
private:
    void activate(InputContext *ic) const {
        if (!current(ic)) return;
        if (action_.source == Source::English) engine_->selectEnglish(ic, generation_, action_.index);
        else if (action_.source == Source::Literal) engine_->selectLiteral(ic, generation_, action_.userKey);
        else engine_->select(ic, generation_, action_.source == Source::Model, action_.index);
    }
    bool current(InputContext *ic) const {
        auto page = page_.lock();
        return page && page->context == ic;
    }
    Engine *engine_;
    std::weak_ptr<CandidatePage> page_;
    uint64_t generation_;
    Action action_;
    bool blockMouseSelection_;
};
std::string tail(const std::string &text, size_t limit) {
    const auto length = utf8::lengthValidated(text);
    if (length == utf8::INVALID_LENGTH) return {};
    if (length <= limit) return text;
    return std::string(utf8::nextNChar(text.begin(), length - limit), text.end());
}
KeyList selectionKeys() {
    return {Key(FcitxKey_1), Key(FcitxKey_2), Key(FcitxKey_3), Key(FcitxKey_4),
            Key(FcitxKey_5), Key(FcitxKey_6), Key(FcitxKey_7), Key(FcitxKey_8),
            Key(FcitxKey_9), Key(FcitxKey_0)};
}
bool phonoEntry(const InputMethodEntry *entry) {
    return entry && (entry->uniqueName() == "phono" || entry->uniqueName() == "phono-shuangpin");
}
Text candidateText(const CandidatePresentation &presentation) {
    Text result;
    for (const auto &part : presentation.pieces)
        result.append(part.text, part.deleted ? TextFormatFlags{TextFormatFlag::Strike, TextFormatFlag::DontCommit}
                                             : TextFormatFlags{});
    return result;
}
SurroundingSnapshot surroundingSnapshot(InputContext *ic, size_t maxBytes) {
    const auto &surrounding = ic->surroundingText();
    if (!surrounding.isValid() || surrounding.text().size() > maxBytes) return {};
    return {surrounding.text(), surrounding.cursor(), surrounding.anchor(), surrounding.isValid()};
}
std::optional<std::string> applicationHistory(InputContext *ic, size_t limit) {
    const auto &surrounding = ic->surroundingText();
    if (!ic->capabilityFlags().test(CapabilityFlag::SurroundingText) || !surrounding.isValid()) return {};
    const auto &text = surrounding.text();
    const auto length = utf8::lengthValidated(text);
    const auto position = std::min(surrounding.cursor(), surrounding.anchor());
    if (length == utf8::INVALID_LENGTH || position > length) return {};
    return tail(std::string(text.begin(), utf8::nextNChar(text.begin(), position)), limit);
}
#ifdef __APPLE__
std::filesystem::path nativeChineseData(bool languageModel) {
    const auto type = languageModel ? StandardPathsType::Addon : StandardPathsType::PkgData;
    const auto filename = languageModel ? "libime/zh_CN.lm" : "libime/sc.dict";
    for (const auto &directory : StandardPaths::global().directories(type)) {
        const auto file = directory.parent_path() / filename;
        if (std::filesystem::is_regular_file(file)) return file;
    }
    throw std::runtime_error(std::string(_("Install the Chinese Addons plugin in Fcitx5 for macOS.")) + " " + filename);
}
#endif
std::shared_ptr<const libime::StaticLanguageModelFile> chineseLanguageModel() {
#ifdef __APPLE__
    return std::make_shared<libime::StaticLanguageModelFile>(nativeChineseData(true).c_str());
#else
    return libime::DefaultLanguageModelResolver::instance().languageModelFileForLanguage("zh_CN");
#endif
}

}

Engine::Engine(Instance *instance, Worker::Inference inference)
    : instance_(instance),
      ime_(std::make_unique<libime::PinyinIME>(
          std::make_unique<libime::PinyinDictionary>(),
          std::make_unique<libime::UserLanguageModel>(
              chineseLanguageModel()))),
      worker_(inference ? std::move(inference) : Worker::Inference([this](const Request &r) { return core_.infer(r); })),
      factory_([this](InputContext &) { return new State(ime_.get(), ++nextContext_); }) {
    dispatcher_.attach(&instance_->eventLoop());
#ifdef __APPLE__
    ime_->dict()->load(libime::PinyinDictionary::SystemDict, nativeChineseData(false).c_str(),
                       libime::PinyinDictFormat::Binary);
#else
    ime_->dict()->load(libime::PinyinDictionary::SystemDict, PHONO_PINYIN_DICT,
                       libime::PinyinDictFormat::Binary);
#endif
#if __has_include(<fcitx-utils/standardpaths.h>)
    auto englishFile = StandardPaths::global().open(StandardPathsType::PkgData, "phono/english.tsv");
#else
    auto englishFile = StandardPath::global().open(StandardPath::Type::PkgData, "phono/english.tsv", O_RDONLY);
#endif
    if (englishFile.isValid()) {
        InputFDStreamBuf buffer(englishFile.fd());
        std::istream stream(&buffer);
        english_.load(stream);
    }
    ime_->setNBest(3);
    ime_->setScoreFilter(1);
    ime_->setPreeditMode(libime::PinyinPreeditMode::RawText);
    ime_->setShuangpinProfile(std::make_shared<libime::ShuangpinProfile>(
        static_cast<libime::ShuangpinBuiltinProfile>(*config_.shuangpin)));
    loadLearning();
    instance_->inputContextManager().registerProperty("phonoState", &factory_);
    reloadConfig();
    watchers_.push_back(instance_->watchEvent(EventType::InputContextSurroundingTextUpdated,
        EventWatcherPhase::Default, [this](Event &event) {
            auto *ic = static_cast<InputContextEvent &>(event).inputContext();
            const auto *entry = instance_->inputMethodEntry(ic);
            if (phonoEntry(entry)) {
                auto *s = state(ic);
                const auto prefix = *config_.surrounding && !sensitive(ic)
                    ? applicationHistory(ic, *config_.historyChars) : std::nullopt;
                const char *action = "unavailable";
                if (prefix) {
                    const auto &surrounding = ic->surroundingText();
                    const auto movedIn = [&](const std::optional<SurroundingSnapshot> &known) {
                        return known && known->valid && surrounding.text() == known->text &&
                            (surrounding.cursor() != known->cursor || surrounding.anchor() != known->anchor);
                    };
                    const bool movedInCommittedDocument = movedIn(s->pendingSurrounding) || movedIn(s->pendingAcknowledged);
                    if (s->pendingHistory && !movedInCommittedDocument && *prefix != *s->pendingHistory &&
                        std::find(s->pendingPrefixes.begin(), s->pendingPrefixes.end(), *prefix) != s->pendingPrefixes.end()) {
                        action = "partial-or-repeated";
                        s->pendingAcknowledged = surroundingSnapshot(ic, 4 * (size_t(*config_.historyChars) + 4096));
                    } else {
                        action = s->pendingHistory ? "acknowledged-or-edited" : "application";
                        s->clearPendingHistory();
                        s->localHistory = *prefix;
                    }
                }
                // Invalid notifications cannot acknowledge a commit. Keep the
                // last known prefix until usable data or an edit/focus reset.
                FCITX_LOGC(contextLog, Debug) << "surrounding id=" << s->id << " frontend=" << ic->frontend()
                    << " capability=" << ic->capabilityFlags().test(CapabilityFlag::SurroundingText)
                    << " valid=" << ic->surroundingText().isValid()
                    << " cursor=" << ic->surroundingText().cursor() << " anchor=" << ic->surroundingText().anchor()
                    << " action=" << action
                    << " leftChars=" << (prefix ? utf8::length(*prefix) : 0)
                    << " pending=" << s->pendingPrefixes.size();
                update(ic);
            }
        }));
    watchers_.push_back(instance_->watchEvent(EventType::InputContextCapabilityChanged,
        EventWatcherPhase::Default, [this](Event &event) {
            auto *ic = static_cast<InputContextEvent &>(event).inputContext();
            if (sensitive(ic)) {
                auto *s = state(ic);
                s->localHistory.clear();
                s->clearPendingHistory();
                s->invalidate();
            }
            const auto *entry = instance_->inputMethodEntry(ic);
            if (phonoEntry(entry)) {
                update(ic);
            }
        }));
}
Engine::~Engine() {
    alive_->store(false);
    watchers_.clear();
    lexicon_.invalidateModel();
    worker_.stop();
    // Property destruction precedes PinyinIME destruction.
    factory_.unregister();
}
State *Engine::state(InputContext *ic) { return ic->propertyFor(&factory_); }
bool Engine::sensitive(InputContext *ic) const {
    return ic->capabilityFlags().testAny(CapabilityFlag::PasswordOrSensitive);
}
std::string Engine::history(InputContext *ic) const {
    if (sensitive(ic)) return {};
    const auto *s = ic->propertyFor(&factory_);
    if (*config_.surrounding) {
        if (s->pendingHistory) return *s->pendingHistory;
        if (const auto prefix = applicationHistory(ic, *config_.historyChars)) return *prefix;
    }
    return tail(s->localHistory, *config_.historyChars);
}
void Engine::recordCommitHistory(InputContext *ic, const std::string &prior, const std::string &text) {
    auto *s = state(ic);
    if (sensitive(ic)) { s->localHistory.clear(); s->clearPendingHistory(); return; }
    s->localHistory = tail(prior + text, *config_.historyChars);
    if (*config_.surrounding && (s->pendingHistory || applicationHistory(ic, *config_.historyChars))) {
        if (!s->pendingHistory) {
            s->pendingSurrounding = surroundingSnapshot(ic, 4 * (size_t(*config_.historyChars) + 4096));
            s->pendingAcknowledged = s->pendingSurrounding;
            s->pendingPrefixes.push_back(prior);
        }
        auto &expected = *s->pendingSurrounding;
        if (expected.valid) {
            const auto begin = utf8::nextNChar(expected.text.begin(), std::min(expected.cursor, expected.anchor));
            const auto end = utf8::nextNChar(expected.text.begin(), std::max(expected.cursor, expected.anchor));
            const auto position = std::min(expected.cursor, expected.anchor) + utf8::length(text);
            expected.text.replace(begin, end, text);
            expected.cursor = expected.anchor = position;
            // Some frontends never confirm commits. Bound document prediction
            // as well as the prefix queue; full-document cursor detection is
            // optional when the retained window becomes too large.
            if (expected.text.size() > 4 * (size_t(*config_.historyChars) + 4096)) expected = {};
        }
        if (s->pendingPrefixes.back() != s->localHistory) s->pendingPrefixes.push_back(s->localHistory);
        if (s->pendingPrefixes.size() > 64) s->pendingPrefixes.erase(s->pendingPrefixes.begin() + 1);
        s->pendingHistory = s->localHistory;
    }
}
void Engine::rankUnigram(State *s) {
    std::vector<std::string> readings;
    if (s->pinyin.useShuangpin()) {
        const auto converted = convertShuangpin(s->pinyin.userInput(), *ime_->shuangpinProfile());
        if (!converted.invalidSpans.empty() || converted.tokens.size() != 1 ||
            converted.tokens.front().end - converted.tokens.front().begin != 2) return;
        readings = converted.tokens.front().alternatives;
    } else {
        for (const auto &[initial, finals] : libime::PinyinEncoder::stringToSyllables(
                 s->pinyin.userInput(), libime::PinyinFuzzyFlag::None))
            for (const auto &[final, fuzzy] : finals)
                if (initial != libime::PinyinInitial::Invalid && final != libime::PinyinFinal::Invalid)
                    readings.push_back(libime::PinyinSyllable(initial, final).toString());
    }
    if (readings.empty()) return;
    const auto &classic = s->pinyin.candidatesToCursor();
    const auto *model = ime_->model();
    std::vector<std::pair<float, size_t>> ranked;
    for (size_t i = 0; i < classic.size(); ++i) {
        const auto &candidate = classic[i];
        if (candidate.size() != 1 || candidate.sentence().front()->to()->index() != s->pinyin.size() ||
            utf8::length(candidate.toString()) != 1) continue;
        const auto spelling = s->pinyin.candidateFullPinyin(candidate);
        if (std::find(readings.begin(), readings.end(), spelling) == readings.end()) continue;
        libime::State next;
        // The static model's null state yields P(word), without BOS or learned bigrams.
        const auto score = model->libime::LanguageModel::score(
            model->libime::LanguageModel::nullState(), *candidate.sentence().front(), next);
        ranked.emplace_back(score, i);
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto &a, const auto &b) {
        return a.first > b.first;
    });
    for (const auto &[score, index] : ranked) s->unigramIndices.push_back(index);
}
void Engine::render(InputContext *ic) {
    auto *s = state(ic);
    auto &panel = ic->inputPanel();
    Text preedit;
    if (!s->pinyin.empty()) {
        const auto [text, cursor] = s->pinyin.preeditWithCursor(libime::PinyinPreeditMode::RawText);
        preedit = Text(text, TextFormatFlag::Underline);
        preedit.setCursor(cursor);
    }
    const bool clientPreedit = ic->capabilityFlags().test(CapabilityFlag::Preedit);
    const bool showClientPreedit = clientPreedit && *config_.showPreedit;
    s->page.reset();
    panel.reset();
    if (!s->pinyin.empty()) {
        s->page = std::make_shared<CandidatePage>(ic);
        // Draw the same preedit in exactly one place: the client field when
        // inline preedit is enabled and supported, otherwise the input window.
        if (showClientPreedit) panel.setClientPreedit(preedit);
        else panel.setPreedit(preedit);
        auto list = std::make_unique<CommonCandidateList>();
        list->setPageSize(*config_.pageSize);
        list->setSelectionKey(selectionKeys());
        const auto &classic = s->pinyin.candidatesToCursor();
        const auto remaining = s->pinyin.userInput().substr(s->pinyin.selectedLength());
        const auto converted = s->pinyin.useShuangpin()
            ? convertShuangpin(remaining, *ime_->shuangpinProfile()) : ShuangpinConversion{};
        auto exact = [&](size_t index) {
            const auto &sentence = classic[index].sentence();
            if (sentence.empty() || sentence.back()->to()->index() != s->pinyin.size()) return false;
            auto spelling = s->pinyin.candidateFullPinyin(classic[index]);
            if (!s->pinyin.useShuangpin()) {
                auto input = remaining;
                std::erase(input, '\''); std::erase(spelling, '\'');
                return input == spelling;
            }
            if (!converted.invalidSpans.empty()) return false;
            std::istringstream readings(spelling);
            std::string reading;
            size_t token = 0;
            while (std::getline(readings, reading, '\'')) {
                if (token >= converted.tokens.size()) return false;
                const auto &alternatives = converted.tokens[token++].alternatives;
                if (std::find(alternatives.begin(), alternatives.end(), reading) == alternatives.end()) return false;
            }
            return token == converted.tokens.size();
        };
        const bool rules = usesRules(*config_.userMode);
        const auto &englishConfig = *config_.dictionary->english;
        s->english = *englishConfig.enabled && !s->splitting && !s->pinyin.selectedLength() &&
            s->pinyin.cursor() == s->pinyin.size()
            ? english_.match(s->pinyin.userInput(), *englishConfig.minLength, *englishConfig.maxDistance) : std::vector<std::string>{};
        std::vector<SourceHits> sources{
            {"user", *config_.userWeight}, {"model", *config_.modelWeight},
            {"english", *config_.englishWeight},
            {"prefix", std::min(*config_.userWeight, std::max(0, *config_.modelWeight - *config_.nativeWeight - 1))},
            {"native", *config_.nativeWeight}};
        auto &user = sources[0].hits;
        auto &native = sources.back().hits;
        auto &prefix = sources[3].hits;
        for (size_t i = 0; i < s->beams.size(); ++i) {
            auto candidate = presentCandidate(s->beams[i], s->invalid, *config_.invalidInput);
            sources[1].hits.push_back({candidate.committed, remaining.size(), {Source::Model, i}});
        }
        for (size_t i = 0; i < s->english.size(); ++i)
            sources[2].hits.push_back({s->english[i], remaining.size(), {Source::English, i}});
        auto addNative = [&](size_t i) {
            const auto &sentence = classic[i].sentence();
            if (sentence.empty()) return;
            const auto consumed = sentence.back()->to()->index() - s->pinyin.selectedLength();
            const auto text = classic[i].toString();
            native.push_back({text, consumed, {Source::Native, i}});
            if (!rules || learned_.empty()) return;
            auto key = s->pinyin.candidateFullPinyin(classic[i]) + "\t" + text;
            if (!learned_.contains(key)) return;
            if (consumed != remaining.size() && utf8::length(text) == 1) {
                native.back().action.userKey = std::move(key);
                return; // Removable, without a user ranking bonus.
            }
            auto &hits = *config_.userWordsExactOnly && !exact(i) ? prefix : user;
            hits.push_back({text, consumed, {Source::Native, i, std::move(key)}});
        };
        std::vector<bool> added(classic.size());
        for (auto i : s->unigramIndices) {
            if (i >= classic.size()) continue;
            addNative(i);
            added[i] = true;
        }
        for (size_t i = 0; i < classic.size(); ++i)
            if (!added[i]) addNative(i);
        if (rules && !s->pinyin.useShuangpin() && s->pinyin.cursor() == s->pinyin.size()) {
            auto flat = remaining;
            std::erase(flat, '\'');
            if (auto it = literals_.find(flat); it != literals_.end())
                for (const auto &key : it->second) {
                    const auto split = key.find('\t');
                    if (remaining.find('\'') != remaining.npos && remaining != key.substr(0, split)) continue;
                    user.push_back({key.substr(split + 1), remaining.size(), {Source::Literal, 0, key}});
                }
        }
        for (auto *hits : {&user, &prefix})
            std::stable_sort(hits->begin(), hits->end(), [&](const Hit &a, const Hit &b) {
                return learned_.at(a.action.userKey) > learned_.at(b.action.userKey);
            });
        for (const auto &action : rankCandidates(sources)) {
            const auto i = action.index;
            Text text;
            switch (action.source) {
            case Source::Model: text = candidateText(presentCandidate(s->beams[i], s->invalid, *config_.invalidInput)); break;
            case Source::Native: text = Text(classic[i].toString()); break;
            case Source::English: text = Text(s->english[i]); break;
            case Source::Literal: text = Text(action.userKey.substr(action.userKey.find('\t') + 1)); break;
            }
            list->append<Word>(this, *s, action, std::move(text),
                               *config_.blockMouseSelection);
        }
        if (!list->empty()) list->setGlobalCursorIndex(0);
        panel.setCandidateList(std::move(list));
        if (!s->error.empty()) panel.setAuxDown(Text(s->error));
        else if (writeFailed_) panel.setAuxDown(Text(_("User word changes could not be saved")));
        else if (!lexicon_.available() && *config_.userMode != UserMode::Disabled)
            panel.setAuxDown(Text(_("User lexicon unavailable")));
        else if (lexicon_.failed() && usesModel(*config_.userMode)) panel.setAuxDown(Text(_("User word encoding failed")));
        else if (auto progress = lexicon_.progress(); progress.pending && usesModel(*config_.userMode) && !*config_.pauseEncoding)
            panel.setAuxDown(Text(std::string(_("Encoding user words")) + " " +
                std::to_string(progress.total - progress.pending) + "/" + std::to_string(progress.total)));
        else if (s->splitting) panel.setAuxDown(Text(_("Dictionary segmentation")));
    }
    ic->updatePreedit();
    ic->updateUserInterface(UserInterfaceComponent::InputPanel);
}
void Engine::update(InputContext *ic) {
    auto *s = state(ic);
    if (sensitive(ic)) { s->localHistory.clear(); s->clearPendingHistory(); }
    s->splitting = s->pinyin.selectedLength() != 0;
    if (s->pinyin.selectedLength() < s->firstEarlySelection) s->firstEarlySelection = 0;
    const bool eligible = *config_.enabled && !s->pinyin.empty() &&
        (!s->splitting || *config_.modelInSplitMode) &&
        s->pinyin.cursor() == s->pinyin.size() &&
        s->pinyin.size() - s->pinyin.selectedLength() <= static_cast<size_t>(*config_.maxChars) && !sensitive(ic) && ic->hasFocus();
    UpdateSnapshot snapshot{s->pinyin.userInput(), s->pinyin.selectedSentence(),
                            eligible ? history(ic) : std::string{}, s->pinyin.cursor(),
                            s->pinyin.selectedLength(), s->splitting, eligible};
    // Frontends can repeat surrounding notifications without changing the
    // effective left context. Keep both completed beams and in-flight work,
    // as well as the user's current candidate page and cursor, in that case.
    if (s->lastUpdate && *s->lastUpdate == snapshot) return;
    s->invalidate();
    s->lastUpdate = std::move(snapshot);
    if (eligible && !s->splitting && *config_.preferUnigram && s->lastUpdate->history.empty()) rankUnigram(s);
    if (eligible && s->unigramIndices.empty() && config_.model->empty())
        s->error = _("Set the model package directory in Phono settings");
    s->awaitingModel = eligible && s->unigramIndices.empty() && !config_.model->empty();
    render(ic);
    if (!s->awaitingModel) return;
    Request request;
    request.contextId = s->id;
    request.pinyin = s->pinyin.userInput().substr(s->pinyin.selectedLength());
    request.history = s->lastUpdate->history + s->lastUpdate->selected;
    FCITX_LOGC(contextLog, Debug) << "request id=" << s->id << " frontend=" << ic->frontend()
        << " source=" << (s->pendingHistory ? "pending" :
            (*config_.surrounding && applicationHistory(ic, *config_.historyChars) ? "application" : "cached-local"))
        << " historyChars=" << utf8::length(request.history);
    request.invalidPolicy = *config_.invalidInput;
    request.settings = settingsFor(config_, s->pinyin.useShuangpin());
    request.settings.modelRevision = lexicon_.revision();
    if (s->pinyin.useShuangpin()) {
        request.explicitSyllables = true;
        auto converted = convertShuangpin(request.pinyin, *ime_->shuangpinProfile());
        const auto &native = s->pinyin.candidates();
        if (!native.empty()) preferShuangpinReading(converted, s->pinyin.candidateFullPinyin(native.front()));
        for (const auto &token : converted.tokens)
            request.syllables.push_back({token.begin, token.end, token.alternatives});
        for (const auto &range : converted.invalidSpans)
            request.invalid.push_back({range.begin, range.end, 0,
                request.pinyin.substr(range.begin, range.end - range.begin)});
    }
    s->cancelled = request.cancelled;
    const auto generation = s->generation;
    const auto cancelled = request.cancelled;
    auto reference = ic->watch();
    auto alive = alive_;
    // Only the event dispatcher is accessed here from the worker thread.
    worker_.submit(std::move(request),
        [this, reference, generation, cancelled, alive](Result result) mutable {
            dispatcher_.schedule(
                [this, reference, generation, cancelled, alive, result = std::move(result)]() mutable {
                    if (!alive->load() || cancelled->load() || !reference.isValid()) return;
                    auto *ic = reference.get();
                    auto *s = state(ic);
                    if (s->generation != generation || !ic->hasFocus() || sensitive(ic)) return;
                    s->awaitingModel = false;
                    s->segments = std::move(result.segments);
                    s->beams = std::move(result.candidates);
                    s->invalid = std::move(result.invalid);
                    if (!result.error.empty()) {
                        FCITX_WARN() << "Phono: " << result.error;
                        s->error = _("Phono inference failed; using dictionary candidates (see log for details)");
                    }
                    render(ic);
                });
        });
}
void Engine::commit(InputContext *ic, const std::string &text, const std::string &pinyin) {
    auto *s = state(ic);
    const auto priorHistory = history(ic);
    s->invalidate();
    const bool learn = !pinyin.empty() && *config_.learning && *config_.userMode != UserMode::Disabled && !sensitive(ic);
    if (learn) {
        const auto key = pinyin + "\t" + text;
        const auto found = learned_.find(key);
        const auto count = found == learned_.end() ? 1 : found->second + (found->second < INT64_MAX);
        changeWord(key, count);
    }
    recordCommitHistory(ic, priorHistory, text);
    s->pinyin.clear();
    s->splitting = false;
    s->firstEarlySelection = 0;
    ic->commitString(text);
    render(ic);
    if (learn) refreshContexts(nullptr, false);
}
void Engine::selectEnglish(InputContext *ic, uint64_t generation, size_t index) {
    auto *s = state(ic);
    if (s->generation != generation || s->splitting || index >= s->english.size()) return;
    const auto text = s->english[index];
    commit(ic, text);
}
// Only resolve readings on selection. A model completion can be absent from
// the dictionary even when each abbreviated syllable has a known reading.
static std::string completionReading(const State &state, const std::string &text) {
    if (!state.invalid.empty() || text.empty()) return {};
    for (const auto &word : state.pinyin.candidatesToCursor()) {
        if (!word.sentence().empty() && word.sentence().back()->to()->index() == state.pinyin.size() &&
            word.toString() == text)
            return state.pinyin.candidateFullPinyin(word);
    }
    if (state.segments.size() != utf8::lengthValidated(text)) return {};
    std::string result;
    auto begin = text.begin();
    for (const auto &segment : state.segments) {
        if (segment.empty()) return {};
        auto end = utf8::nextNChar(begin, 1);
        std::string reading;
        for (const auto &[initial, finals] : libime::PinyinEncoder::stringToSyllables(
                 segment, libime::PinyinFuzzyFlag::None))
            for (const auto &[final, fuzzy] : finals)
                if (initial != libime::PinyinInitial::Invalid && final != libime::PinyinFinal::Invalid &&
                    libime::PinyinSyllable(initial, final).toString() == segment)
                    reading = segment;
        if (reading.empty()) {
            libime::PinyinContext lookup(state.pinyin.ime());
            lookup.type(segment);
            const std::string character(begin, end);
            for (const auto &word : lookup.candidates()) {
                if (word.toString() == character) {
                    reading = lookup.candidateFullPinyin(word);
                    break;
                }
            }
        }
        if (reading.empty()) return {};
        if (!result.empty()) result += "'";
        result += reading;
        begin = end;
    }
    return result;
}

void Engine::select(InputContext *ic, uint64_t generation, bool model, size_t index) {
    auto *s = state(ic);
    if (s->generation != generation) return;
    const bool learn = *config_.learning && !s->firstEarlySelection && !s->awaitingModel &&
        (!s->splitting || *config_.learnSplitWords) && !sensitive(ic);
    if (model) {
        if (index >= s->beams.size()) return;
        const auto text = presentCandidate(s->beams[index], s->invalid, *config_.invalidInput).committed;
        std::string reading;
        if (learn && s->splitting) {
            const auto suffix = completionReading(*s, text);
            const auto prefix = s->pinyin.selectedFullPinyin();
            if (!prefix.empty() && !suffix.empty()) reading = prefix + "'" + suffix;
        }
        commit(ic, s->pinyin.selectedSentence() + text, reading);
    } else {
        if (index >= s->pinyin.candidatesToCursor().size()) return;
        const bool early = s->awaitingModel;
        s->invalidate();
        s->pinyin.selectCandidatesToCursor(index);
        if (s->pinyin.selected()) {
            commit(ic, s->pinyin.selectedSentence(), learn ? s->pinyin.selectedFullPinyin() : std::string{});
        } else {
            if (early && !s->firstEarlySelection) s->firstEarlySelection = s->pinyin.selectedLength();
            update(ic);
        }
    }
}
void Engine::keyEvent(const InputMethodEntry &, KeyEvent &event) {
    if (event.isRelease()) return;
    if (event.key().isModifier()) return;
    auto *ic = event.inputContext();
    auto *s = state(ic);
    const auto normalized = event.key().normalize();
    const auto sym = normalized.sym();
    const auto modifiers = normalized.states();
    const bool tab = sym == FcitxKey_Tab && (!modifiers || modifiers == KeyStates{KeyState::Shift});
    // Older Fcitx normalizers strip Shift from Tab. The raw key preserves its
    // direction and also covers ISO_Left_Tab with or without a Shift flag.
    const bool reverseTab = tab && (event.rawKey().sym() == FcitxKey_ISO_Left_Tab ||
                                   event.rawKey().states().test(KeyState::Shift));
    const bool previousPage = reverseTab || (!modifiers &&
        (sym == FcitxKey_Page_Up || sym == FcitxKey_minus || sym == FcitxKey_underscore));
    const bool nextPage = (tab && !reverseTab) || (!modifiers &&
        (sym == FcitxKey_Page_Down || sym == FcitxKey_plus || sym == FcitxKey_equal));
    if (!s->pinyin.empty() && (previousPage || nextPage)) {
        if (s->cancelled) s->cancelled->store(true);
        if (const auto list = ic->inputPanel().candidateList(); list && list->toPageable()) {
            if (previousPage) list->toPageable()->prev(); else list->toPageable()->next();
            ic->updateUserInterface(UserInterfaceComponent::InputPanel);
        }
        event.filterAndAccept();
        return;
    }
    if (normalized.states()) {
        // Forwarded application shortcuts can edit text outside this engine.
        s->localHistory.clear();
        s->clearPendingHistory();
        if (s->cancelled) s->cancelled->store(true);
        return;
    }
    if ((sym >= FcitxKey_a && sym <= FcitxKey_z) ||
        (sym >= FcitxKey_A && sym <= FcitxKey_Z) ||
        (sym == FcitxKey_apostrophe && !s->pinyin.empty()) ||
        (sym == FcitxKey_semicolon && !s->pinyin.empty() && s->pinyin.useShuangpin() &&
         ime_->shuangpinProfile()->validInput().contains(';'))) {
        s->pinyin.type(static_cast<uint32_t>(sym));
        event.filterAndAccept();
        update(ic);
        return;
    }
    if (s->pinyin.empty()) {
        if (punctuation(ic, normalized)) event.filterAndAccept();
        else { s->localHistory.clear(); s->clearPendingHistory(); }
        return;
    }
    auto list = ic->inputPanel().candidateList();
    auto choose = [&](int index) {
        if (!list || index < 0 || index >= list->size()) return false;
        const auto &candidate = list->candidate(index);
        if (const auto *word = dynamic_cast<const Word *>(&candidate))
            word->selectFromKeyboard(ic);
        else
            candidate.select(ic);
        return true;
    };
    if (sym >= FcitxKey_1 && sym <= FcitxKey_9) {
        if (choose(sym - FcitxKey_1)) event.filterAndAccept();
        return;
    }
    if (sym == FcitxKey_0) { if (choose(9)) event.filterAndAccept(); return; }
    if (sym == FcitxKey_space) {
        event.filterAndAccept();
        if (!choose(list && list->cursorIndex() >= 0 ? list->cursorIndex() : 0))
            commit(ic, s->pinyin.selectedSentence() + s->pinyin.userInput().substr(s->pinyin.selectedLength()));
        return;
    }
    if (sym == FcitxKey_Return || sym == FcitxKey_KP_Enter) {
        commit(ic, s->pinyin.selectedSentence() + s->pinyin.userInput().substr(s->pinyin.selectedLength()));
        event.filterAndAccept();
        return;
    }
    if (sym == FcitxKey_Escape) {
        s->invalidate();
        s->pinyin.clear();
        s->splitting = false;
        s->firstEarlySelection = 0;
        render(ic);
        event.filterAndAccept();
        return;
    }
    if (sym == FcitxKey_Down || sym == FcitxKey_Up) {
        // Do not reorder a list while the user is navigating it.
        if (s->cancelled) s->cancelled->store(true);
        if (list) {
            if (sym == FcitxKey_Down && list->toCursorMovable()) list->toCursorMovable()->nextCandidate();
            else if (sym == FcitxKey_Up && list->toCursorMovable()) list->toCursorMovable()->prevCandidate();
            ic->updateUserInterface(UserInterfaceComponent::InputPanel);
        }
        event.filterAndAccept();
        return;
    }
    if (sym == FcitxKey_BackSpace) {
        if (s->pinyin.cursor() == s->pinyin.selectedLength() && s->pinyin.selectedLength()) s->pinyin.cancel();
        else s->pinyin.backspace();
    } else if (sym == FcitxKey_Delete) {
        const auto index = list && list->cursorIndex() >= 0 ? list->cursorIndex() : 0;
        if (list && index < list->size()) {
            const auto *word = dynamic_cast<const Word *>(&list->candidate(index));
            if (word && word->forget(ic)) { event.filterAndAccept(); return; }
        }
        s->pinyin.del();
    }
    else if (sym == FcitxKey_Left) {
        if (s->pinyin.cursor() == s->pinyin.selectedLength() && s->pinyin.selectedLength()) s->pinyin.cancel();
        else if (s->pinyin.cursor()) s->pinyin.setCursor(s->pinyin.cursor() - 1);
    } else if (sym == FcitxKey_Right) s->pinyin.setCursor(std::min(s->pinyin.size(), s->pinyin.cursor() + 1));
    else if (sym == FcitxKey_Home) s->pinyin.setCursor(s->pinyin.selectedLength());
    else if (sym == FcitxKey_End) s->pinyin.setCursor(s->pinyin.size());
    else {
        // Commit the current default before passing punctuation to the app.
        if (!choose(list && list->cursorIndex() >= 0 ? list->cursorIndex() : 0))
            commit(ic, s->pinyin.selectedSentence() + s->pinyin.userInput().substr(s->pinyin.selectedLength()));
        // A partial dictionary selection must not leak this key to the app.
        if (!s->pinyin.empty()) event.filterAndAccept();
        else if (punctuation(ic, normalized)) event.filterAndAccept();
        else { s->localHistory.clear(); s->clearPendingHistory(); }
        return;
    }
    event.filterAndAccept();
    update(ic);
}
bool Engine::punctuation(InputContext *ic, const Key &key) {
    if (sensitive(ic) || key.isKeyPad()) return false;
    const auto unicode = Key::keySymToUnicode(key.sym());
    if (!unicode) return false;
    auto *module = instance_->addonManager().addon("punctuation", true);
    if (!module) return false;
    const auto [before, after] = module->call<IPunctuation::pushPunctuationV2>("zh_CN", ic, unicode);
    if (before.empty()) return false;
    auto *s = state(ic);
    const auto prior = history(ic);
    s->invalidate();
    recordCommitHistory(ic, prior, before);
    const auto paired = before + after;
    if (!after.empty() && ic->capabilityFlags().test(CapabilityFlag::CommitStringWithCursor))
        ic->commitStringWithCursor(paired, utf8::length(before));
    else {
        ic->commitString(paired);
        for (size_t i = 0; i < utf8::length(after); ++i) ic->forwardKey(Key(FcitxKey_Left));
    }
    render(ic);
    return true;
}
void Engine::reset(const InputMethodEntry &, InputContextEvent &event) {
    auto *ic = event.inputContext();
    auto *s = state(ic);
    s->invalidate();
    s->pinyin.clear();
    s->splitting = false;
    s->firstEarlySelection = 0;
    s->localHistory.clear();
    s->clearPendingHistory();
    render(ic);
}
void Engine::deactivate(const InputMethodEntry &entry, InputContextEvent &event) {
    // A deliberate mode switch commits the original spelling. Focus loss and
    // capability changes (e.g. password fields) must never submit pending text.
    if (event.type() == EventType::InputContextSwitchInputMethod &&
        static_cast<InputContextSwitchInputMethodEvent &>(event).reason() !=
            InputMethodSwitchedReason::CapabilityChanged) {
        auto *ic = event.inputContext();
        auto *s = state(ic);
        if (!s->pinyin.empty())
            commit(ic, s->pinyin.selectedSentence() +
                s->pinyin.userInput().substr(s->pinyin.selectedLength()));
    }
    reset(entry, event);
    state(event.inputContext())->localHistory.clear();
    state(event.inputContext())->clearPendingHistory();
}
void Engine::activate(const InputMethodEntry &entry, InputContextEvent &event) {
    auto *ic = event.inputContext();
    state(ic)->pinyin.setUseShuangpin(entry.uniqueName() == "phono-shuangpin");
    // These modules own their native status actions, shortcuts, punctuation
    // mappings, quote state, numeric exceptions and full-width commit filter.
    for (const auto *name : {"punctuation", "fullwidth"}) {
        instance_->addonManager().addon(name, true);
        if (auto *action = instance_->userInterfaceManager().lookupAction(name))
            ic->statusArea().addAction(StatusGroup::InputMethod, action);
    }
    // Fallback history cannot track application edits while unfocused.
    state(event.inputContext())->localHistory.clear();
    state(event.inputContext())->clearPendingHistory();
    update(event.inputContext());
}
void Engine::invokeActionImpl(const InputMethodEntry &, InvokeActionEvent &event) {
    if (event.cursor() < 0 || event.action() != InvokeActionEvent::Action::LeftClick) return;
    auto *s = state(event.inputContext());
    const auto selected = utf8::length(s->pinyin.selectedSentence());
    if (static_cast<size_t>(event.cursor()) < selected) {
        s->pinyin.cancel();
    } else {
        const auto position = s->pinyin.selectedLength() + event.cursor() - selected;
        if (position > s->pinyin.size()) return;
        s->pinyin.setCursor(position);
    }
    event.filter();
    update(event.inputContext());
}
const Configuration *Engine::getConfig() const {
    auto p = lexicon_.progress();
    config_.pauseEncoding.status = writeFailed_ ? _("User word changes could not be saved") :
        !lexicon_.available() ? _("User lexicon unavailable") :
        lexicon_.failed() ? _("User word encoding failed") :
        std::to_string(p.total - p.pending) + "/" + std::to_string(p.total) +
        ", " + _("Unsupported") + " " + std::to_string(p.unsupported);
    return &config_;
}
void Engine::setConfig(const RawConfig &raw) {
    const auto previousScheme = *config_.shuangpin;
    loadSettings(config_, raw, true);
    safeSaveAsIni(config_, "conf/phono.conf");
    configChanged(previousScheme != *config_.shuangpin);
}
void Engine::configChanged(bool shuangpinChanged) {
    if (configuredModel_ != *config_.model) {
        configuredModel_ = *config_.model;
        lexicon_.invalidateModel();
    }
    lexicon_.pause(*config_.pauseEncoding || !*config_.enabled || !usesModel(*config_.userMode) || config_.model->empty());
    ime_->dict()->setFlags(libime::PinyinDictionary::UserDict,
        usesRules(*config_.userMode) ? libime::PinyinDictFlag::NoFlag : libime::PinyinDictFlag::Disabled);
    if (shuangpinChanged) ime_->setShuangpinProfile(std::make_shared<libime::ShuangpinProfile>(
        static_cast<libime::ShuangpinBuiltinProfile>(*config_.shuangpin)));
    refreshContexts(nullptr, true);
}
void Engine::refreshContexts(InputContext *origin, bool configChange) {
    // Each context owns a separate libime lattice and a candidate generation.
    // A lexicon edit must not discard unacknowledged surrounding-text history.
    instance_->inputContextManager().foreach([this, origin, configChange](InputContext *ic) {
        if (ic->property("phonoState")) {
            auto *s = state(ic);
            if (!configChange && s->pinyin.empty()) return true;
            s->invalidate();
            if (configChange) s->clearPendingHistory();
            if (!s->pinyin.empty()) {
                const auto cursor = s->pinyin.cursor();
                const auto begin = s->pinyin.selectedLength();
                const auto input = s->pinyin.userInput().substr(begin);
                s->pinyin.erase(begin, s->pinyin.size());
                s->pinyin.type(input);
                s->pinyin.setCursor(cursor);
            }
            const auto *entry = instance_->inputMethodEntry(ic);
            const auto list = ic->inputPanel().candidateList();
            const bool ownsList = list && !list->empty() && dynamic_cast<const Word *>(&list->candidate(0));
            if (ic == origin || phonoEntry(entry) || (!configChange && ownsList)) update(ic);
        }
        return true;
    });
}
void Engine::reloadConfig() {
    const auto previousScheme = *config_.shuangpin;
    RawConfig raw;
    readAsIni(raw, "conf/phono.conf");
    loadSettings(config_, raw);
    configChanged(previousScheme != *config_.shuangpin);
}
void Engine::save() {
    safeSaveAsIni(config_, "conf/phono.conf");
}
void Engine::loadLearning() {
    try {
        auto path = userDatabase();
        if (!std::filesystem::exists(path)) {
            auto file = openUserData("phono/learning.json");
            if (file.isValid()) {
                InputFDStreamBuf buffer(file.fd());
                std::istream in(&buffer);
                const auto data = nlohmann::json::parse(in);
                for (const auto &[key, count] : data.at("selections").items())
                    if (count.is_number_integer() && count.get<int64_t>() > 0)
                        learned_[key] = count.get<int64_t>();
            } else {
                // Import legacy vocabulary once. Dictionary weights are not selection counts.
                auto legacy = openUserData("phono/user.dict");
                if (legacy.isValid()) {
                    InputFDStreamBuf buffer(legacy.fd());
                    std::istream in(&buffer);
                    libime::PinyinDictionary dictionary;
                    dictionary.load(libime::PinyinDictionary::UserDict, in, libime::PinyinDictFormat::Binary);
                    std::stringstream exported;
                    dictionary.save(libime::PinyinDictionary::UserDict, exported, libime::PinyinDictFormat::Text);
                    std::string line, text, pinyin;
                    while (std::getline(exported, line)) {
                        std::istringstream fields(line);
                        if (fields >> std::quoted(text) >> pinyin) learned_[pinyin + "\t" + text] = 1;
                    }
                }
            }
        }
        lexicon_.open(path, learned_);
        for (const auto &[key, count] : learned_) indexWord(key);
    } catch (const std::exception &) {
        learned_.clear();
        FCITX_WARN() << "Phono: could not load user lexicon";
    }
}
void Engine::indexWord(const std::string &key) {
    const auto sep = key.find('\t');
    auto pinyin = key.substr(0, sep);
    auto word = key.substr(sep + 1);
    // libime's segmentation expects one full syllable per character.
    if (utf8::length(word) == 1 + size_t(std::count(pinyin.begin(), pinyin.end(), '\''))) {
        try {
            ime_->dict()->addWord(libime::PinyinDictionary::UserDict, pinyin, word);
            // Invalid full pinyin throws during addWord, including on libime 1.1.5.
            return;
        } catch (const std::exception &) {}
    }
    std::erase(pinyin, '\'');
    literals_[pinyin].push_back(key);
}
void Engine::selectLiteral(InputContext *ic, uint64_t generation, const std::string &key) {
    auto *s = state(ic);
    if (generation != s->generation || !learned_.contains(key)) return;
    const auto sep = key.find('\t');
    const auto reading = s->awaitingModel || s->splitting ? std::string{} : key.substr(0, sep);
    commit(ic, s->pinyin.selectedSentence() + key.substr(sep + 1), reading);
}
bool Engine::forget(InputContext *ic, uint64_t generation, std::string key) {
    auto *s = state(ic);
    if (!usesRules(*config_.userMode) || generation != s->generation || !learned_.contains(key)) return false;
    changeWord(key, 0);
    refreshContexts(ic, false);
    return true;
}

void Engine::changeWord(const std::string &key, int64_t count) {
    if (!lexicon_.available()) {
        writeFailed_ = true;
        return;
    }
    // An unrelated completion already in flight must not dismiss an error.
    writeFailed_ = false;
    const auto previous = learned_.find(key);
    auto [it, inserted] = pendingWords_.try_emplace(key, PendingWord{
        previous == learned_.end() ? 0 : previous->second, 0});
    ++it->second.outstanding;
    displayWord(key, count);
    worker_.persist([this, key, count, alive = alive_] {
        bool saved = false;
        try {
            const auto sep = key.find('\t');
            saved = lexicon_.change(key.substr(0, sep), key.substr(sep + 1), count);
        } catch (const std::exception &) {}
        if (!saved) FCITX_WARN() << "Phono: user lexicon write failed";
        if (!alive->load()) return;
        dispatcher_.schedule([this, key, count, saved, alive] {
            if (!alive->load()) return;
            // Writes and completions are FIFO. Never undo a newer edit to this key.
            auto it = pendingWords_.find(key);
            auto &record = it->second;
            if (saved) record.confirmed = count;
            if (--record.outstanding) return;
            const auto confirmed = record.confirmed;
            pendingWords_.erase(it);
            if (!saved) {
                writeFailed_ = true;
                displayWord(key, confirmed);
                refreshContexts(nullptr, false);
            }
        });
    });
}

void Engine::displayWord(const std::string &key, int64_t count) {
    if (count) {
        if (learned_.insert_or_assign(key, count).second) indexWord(key);
        return;
    }
    if (!learned_.erase(key)) return;
    const auto sep = key.find('\t');
    const auto text = key.substr(sep + 1);
    const auto pinyin = key.substr(0, sep);
    auto flat = pinyin;
    std::erase(flat, '\'');
    auto it = literals_.find(flat);
    if (it == literals_.end() || !std::erase(it->second, key))
        ime_->dict()->removeWord(libime::PinyinDictionary::UserDict, pinyin, text);
    else if (it->second.empty()) literals_.erase(it);
}
} // namespace phono_fcitx
