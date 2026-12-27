#include "addon.h"
#include "check.h"
#include <fcitx-utils/event.h>
#include <fcitx/addonmanager.h>
#include <fcitx/candidatelist.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputpanel.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <getopt.h>

using namespace fcitx;
using namespace phono_fcitx;
class Context : public InputContext {
public:
    explicit Context(InputContextManager &manager) : InputContext(manager, "memory-test") { created(); }
    ~Context() override { destroy(); }
    const char *frontend() const override { return "test"; }
    void commitStringImpl(const std::string &text) override { committed += text; }
    void deleteSurroundingTextImpl(int, unsigned int) override {}
    void forwardKeyImpl(const ForwardKeyEvent &) override {}
    void updatePreeditImpl() override {}
    std::string committed;
};
void run(int phase, int scenario = 0) {
    optind = 0;
    char name[] = "memory-test", disable[] = "--disable=all";
    char *argv[] = {name, disable, nullptr};
    Instance instance(2, argv);
    instance.addonManager().registerDefaultLoader(nullptr);
    instance.initialize();
    if (phase == 10) {
        Context context(instance.inputContextManager());
        context.focusIn();
        std::shared_ptr<CandidateList> retained;
        {
            Engine engine(&instance);
            RawConfig settings;
            settings.setValueByPath("Enabled", "False");
            engine.setConfig(settings);
            InputMethodEntry entry("phono", "Phono", "zh_CN", "phono");
            KeyEvent event(&context, Key(FcitxKey_n), false);
            engine.keyEvent(entry, event);
            retained = context.inputPanel().candidateList();
            CHECK(retained && !retained->empty());
        }
        retained->candidate(0).select(&context);
        CHECK(context.committed.empty());
        return;
    }
    Engine engine(&instance, [phase](const Request &request) {
        if (phase == 6 && request.history == "前倪" &&
            (request.pinyin == "haom" || request.pinyin == "hcma")) {
            Result result{{"豪马"}, {}, 1};
            result.segments = {"hao", request.explicitSyllables ? "ma" : "m"};
            return result;
        }
        return phase == 5 ? Result{{"模型", "模型二"}, {}, 3} : Result{{"倪好嘛", "模型"}, {}, 3};
    });
    Context ic(instance.inputContextManager());
    ic.setCapabilityFlags({CapabilityFlag::Preedit});
    ic.focusIn();
    InputMethodEntry entry("phono", "Phono", "zh_CN", "phono");
    RawConfig config;
    config.setValueByPath("Enabled", "False");
    config.setValueByPath("PreferUnigramSingleSyllable", "False");
    config.setValueByPath("UserWordsEnabled", "True");
    config.setValueByPath("UserWordsFirst", "True");
    config.setValueByPath("UserWordsExactOnly", "True");
    config.setValueByPath("Learning", "True");
    engine.setConfig(config);
    auto key = [&](KeySym symbol) {
        KeyEvent event(&ic, Key(symbol), false);
        engine.keyEvent(entry, event);
        CHECK(event.accepted());
    };
    auto type = [&](const std::string &text) { for (unsigned char c : text) key(static_cast<KeySym>(c)); };
    auto first = [&] { return ic.inputPanel().candidateList()->candidate(0).text().toString(); };
    auto *state = engine.state(&ic);
    auto choose = [&](const std::string &text) {
        const auto &candidates = state->pinyin.candidatesToCursor();
        for (size_t i = 0; i < candidates.size(); ++i)
            if (candidates[i].toString() == text) { engine.select(&ic, state->generation, false, i); return; }
        throw std::runtime_error("missing phrase component: " + text);
    };
    auto waitModel = [&](std::function<void()> afterPrefix = {}) {
        const auto deadline = now(CLOCK_MONOTONIC) + 2000000;
        bool ready = false;
        auto timer = instance.eventLoop().addTimeEvent(CLOCK_MONOTONIC, now(CLOCK_MONOTONIC), 0,
            [&](EventSourceTime *timer, uint64_t) {
                if (afterPrefix && !state->beams.empty()) {
                    afterPrefix();
                    afterPrefix = {};
                }
                ready = !state->beams.empty();
                if (ready || now(CLOCK_MONOTONIC) > deadline) { instance.eventLoop().exit(); return false; }
                timer->setTime(now(CLOCK_MONOTONIC) + 2000); timer->setOneShot(); return true;
            });
        instance.eventLoop().exec(); CHECK(ready);
    };
    if (phase == 8 || phase == 9) {
        if (phase == 9 || scenario == 1) {
            type("aizhushou");
            key(FcitxKey_space); // Queue an UPDATE and a DELETE before processing either completion.
        }
        type("aizhushou");
        CHECK(first() == "AI助手");
        key(FcitxKey_Delete);
        CHECK(first() != "AI助手");
        // Inference is queued after both edits. Its delivery is a barrier for
        // their completion callbacks, independent of filesystem latency.
        config.setValueByPath("Enabled", "True");
        config.setValueByPath("ModelDirectory", "/test/model");
        engine.setConfig(config);
        InputContextEvent activatedForWrite(&ic, EventType::InputContextFocusIn);
        engine.activate(entry, activatedForWrite);
        waitModel();
        if (phase == 9) {
            CHECK(first() != "AI助手");
            return;
        }
        CHECK(first() == "AI助手" && !ic.inputPanel().auxDown().empty());
        CHECK(ic.committed == (scenario ? "AI助手" : "") && state->pinyin.userInput() == "aizhushou");
    } else if (phase == 6) {
        config.setValueByPath("Enabled", "True");
        config.setValueByPath("ModelDirectory", "/test/model");
        config.setValueByPath("LearnSplitWords", scenario == 2 ? "False" : "True");
        engine.setConfig(config);
        const bool pairs = scenario == 3;
        InputMethodEntry mode(pairs ? "phono-shuangpin" : "phono", "Phono", "zh_CN", "phono");
        InputContextEvent activated(&ic, EventType::InputContextFocusIn);
        engine.activate(mode, activated);
        state->localHistory = "前";
        if (scenario == 4) {
            type("ni");
            key(FcitxKey_Down); // Freeze the pending list before selecting.
            choose("倪");
            CHECK(ic.committed == "倪");
            return;
        }
        type(pairs ? "nihcma" : "nihaom");
        auto prefix = [&] {
            choose("倪");
            CHECK(state->splitting && state->awaitingModel);
            CHECK(state->localHistory == "前");
        };
        if (scenario == 1) { prefix(); waitModel(); }
        else waitModel(prefix);
        CHECK(first() == "豪马");
        key(FcitxKey_space);
        CHECK(ic.committed == "倪豪马");
        CHECK(state->localHistory == "前倪豪马");
    } else if (phase == 7) {
        type("aizhushou"); CHECK(first() == "AI助手");
        key(FcitxKey_space); CHECK(ic.committed == "AI助手");
        type("iphoneshouji"); CHECK(first() == "iPhone手机");
        key(FcitxKey_Delete); CHECK(first() != "iPhone手机"); key(FcitxKey_Escape);
        type("agu"); CHECK(first() == "A股"); key(FcitxKey_Escape);
        type("sanhao"); CHECK(first() == "3号"); key(FcitxKey_Escape);
        config.setValueByPath("UserWordMode", "Model only");
        engine.setConfig(config);
        type("aizhushou"); CHECK(first() != "AI助手"); key(FcitxKey_Escape);
        config.setValueByPath("UserWordMode", "Rules only");
        engine.setConfig(config);
        type("aizhushou"); CHECK(first() == "AI助手"); key(FcitxKey_Escape);
        config.setValueByPath("UserWordMode", "Hybrid");
        config.setValueByPath("UserWeight", "40");
        config.setValueByPath("Enabled", "True");
        config.setValueByPath("ModelDirectory", "/test/model");
        engine.setConfig(config);
        type("aizhushou"); waitModel();
        auto list = ic.inputPanel().candidateList();
        CHECK(first() == "倪好嘛" && list->candidate(2).text().toString() == "AI助手");
        key(FcitxKey_Escape);
    } else if (phase == 5) {
        type("nihaoma"); choose("倪"); choose("好"); choose("嘛");
        const bool pairs = scenario & 4, enabled = scenario & 2, firstWord = scenario & 1;
        InputMethodEntry mode(pairs ? "phono-shuangpin" : "phono", "Phono", "zh_CN", "phono");
        InputContextEvent activated(&ic, EventType::InputContextFocusIn);
        engine.activate(mode, activated);
        const auto input = pairs ? "nihcma" : "nihaoma";
        type(input); CHECK(first() == "倪好嘛");
        // Disabling and re-enabling affects an existing composition, without erasing its memory.
        config.setValueByPath("UserWordsEnabled", "False"); engine.setConfig(config); engine.activate(mode, activated);
        CHECK(state->pinyin.userInput() == input && first() != "倪好嘛");
        config.setValueByPath("UserWordsEnabled", "True"); engine.setConfig(config); engine.activate(mode, activated);
        CHECK(first() == "倪好嘛"); key(FcitxKey_Escape);
        config.setValueByPath("Enabled", "True");
        config.setValueByPath("ModelDirectory", "/test/model");
        config.setValueByPath("Learning", "False");
        config.setValueByPath("UserWordsEnabled", enabled ? "True" : "False");
        config.setValueByPath("UserWordsFirst", firstWord ? "True" : "False");
        const bool englishFirst = scenario & 8;
        config.setValueByPath("DefaultDictionary/English/BeforeModel", englishFirst ? "True" : "False");
        config.setValueByPath("DefaultDictionary/English/MaximumDistance", "0");
        engine.setConfig(config); engine.activate(mode, activated);
        type(input); waitModel();
        std::vector<std::string> expected;
        if (enabled && firstWord) expected.push_back("倪好嘛");
        if (englishFirst) expected.push_back(input);
        expected.insert(expected.end(), {"模型", "模型二"});
        if (enabled && !firstWord) expected.push_back("倪好嘛");
        if (!englishFirst) expected.push_back(input);
        auto ordered = ic.inputPanel().candidateList();
        for (size_t i = 0; i < expected.size(); ++i)
            CHECK(ordered->candidate(i).text().toString() == expected[i]);
        if (enabled) {
            auto list = ic.inputPanel().candidateList();
            int index = 0;
            while (index < list->size() && list->candidate(index).text().toString() != "倪好嘛") ++index;
            CHECK(index < list->size());
            for (int i = 0; i < index; ++i) key(FcitxKey_Down);
            const auto cancelled = state->cancelled;
            key(FcitxKey_Delete);
            CHECK(state->pinyin.userInput() == input && state->beams.empty());
            CHECK(state->cancelled && state->cancelled != cancelled);
        }
    } else if (phase == 4) {
        type("nihao"); choose("倪"); choose("好");
        config.setValueByPath("Enabled", "True");
        config.setValueByPath("ModelDirectory", "/test/model");
        const bool pairs = scenario & 4, exactOnly = scenario & 2, longer = scenario & 1;
        config.setValueByPath("UserWordsExactOnly", exactOnly ? "True" : "False");
        engine.setConfig(config);
        InputMethodEntry mode(pairs ? "phono-shuangpin" : "phono", "Phono", "zh_CN", "phono");
        InputContextEvent activated(&ic, EventType::InputContextFocusIn);
        engine.activate(mode, activated);
        type(pairs ? (longer?"nihcma":"nihc") : (longer?"nihaoma":"nihao"));
        waitModel();
        CHECK(first() == ((!exactOnly || !longer) ? "倪好" : "倪好嘛"));
        key(FcitxKey_Escape);
    } else if (phase == 3) {
        config.setValueByPath("UserWordsExactOnly", "False"); engine.setConfig(config);
        type("ni"); choose("倪");
        type("ni"); CHECK(first() == "倪"); key(FcitxKey_Escape);
        type("nihaoma"); CHECK(first() != "倪");
        auto list = ic.inputPanel().candidateList();
        const auto all = list->toBulk();
        CHECK(all);
        int index = 0;
        while (index < all->totalSize() && all->candidateFromAll(index).text().toString() != "倪") ++index;
        CHECK(index < all->totalSize());
        for (int i = 0; i < index; ++i) key(FcitxKey_Down);
        const auto before = state->generation;
        key(FcitxKey_Delete);
        CHECK(state->generation != before && state->pinyin.userInput() == "nihaoma");
        key(FcitxKey_Escape);
        type("ni"); choose("倪");
        InputMethodEntry pairs("phono-shuangpin", "Phono", "zh_CN", "phono");
        InputContextEvent activated(&ic, EventType::InputContextFocusIn);
        engine.activate(pairs, activated);
        type("nihcma"); CHECK(first() != "倪");
        key(FcitxKey_Escape);
    } else if (phase == 0) {
        Context other(instance.inputContextManager());
        for (char c : std::string("nihaoma")) {
            KeyEvent event(&other, Key(static_cast<KeySym>(c)), false);
            engine.keyEvent(entry, event);
        }
        auto stale = other.inputPanel().candidateList();
        type("nihaoma");
        choose("倪"); choose("好"); choose("嘛");
        CHECK(ic.committed == "倪好嘛");
        stale->candidate(0).select(&other);
        CHECK(other.committed.empty());
        CHECK(other.inputPanel().candidateList()->candidate(0).text().toString() == "倪好嘛");
        type("nihaoma"); CHECK(first() == "倪好嘛");
        key(FcitxKey_space);
        // Cancellation does not learn a partially selected phrase.
        type("nihaoma"); choose("倪"); key(FcitxKey_Escape);
    } else if (phase == 1) {
        config.setValueByPath("Enabled", "True");
        config.setValueByPath("ModelDirectory", "/test/model");
        engine.setConfig(config);
        type("nihaoma"); CHECK(first() == "倪好嘛");
        auto beforeModel = ic.inputPanel().candidateList();
        const auto deadline = now(CLOCK_MONOTONIC) + 2000000;
        bool ready = false;
        auto timer = instance.eventLoop().addTimeEvent(CLOCK_MONOTONIC, now(CLOCK_MONOTONIC), 0,
            [&](EventSourceTime *timer, uint64_t) {
                ready = !state->beams.empty();
                if (ready || now(CLOCK_MONOTONIC) > deadline) { instance.eventLoop().exit(); return false; }
                timer->setTime(now(CLOCK_MONOTONIC) + 2000); timer->setOneShot(); return true;
            });
        instance.eventLoop().exec(); CHECK(ready);
        beforeModel->candidate(0).select(&ic);
        CHECK(ic.committed.empty() && state->pinyin.userInput() == "nihaoma");
        CHECK(first() == "倪好嘛");
        Context other(instance.inputContextManager());
        for (char c : std::string("nihaoma")) {
            KeyEvent event(&other, Key(static_cast<KeySym>(c)), false);
            engine.keyEvent(entry, event);
        }
        auto otherState = engine.state(&other);
        const auto otherGeneration = otherState->generation;
        auto stale = other.inputPanel().candidateList();
        CHECK(stale && stale->candidate(0).text().toString() == "倪好嘛");
        // A duplicate model candidate must retain the dictionary's removable identity.
        key(FcitxKey_Delete);
        CHECK(state->pinyin.userInput() == "nihaoma");
        CHECK(ic.committed.empty());
        CHECK(first() != "倪好嘛");
        CHECK(otherState->generation != otherGeneration);
        stale->candidate(0).select(&other);
        CHECK(other.committed.empty() && otherState->pinyin.userInput() == "nihaoma");
        CHECK(other.inputPanel().candidateList()->candidate(0).text().toString() != "倪好嘛");
    } else {
        type("nihaoma"); CHECK(first() != "倪好嘛");
        key(FcitxKey_Escape);
        // Learn again and use the same record through shuangpin.
        type("nihaoma"); choose("倪"); choose("好"); choose("嘛");
        InputMethodEntry pairs("phono-shuangpin", "Phono", "zh_CN", "phono");
        InputContextEvent activated(&ic, EventType::InputContextFocusIn);
        engine.activate(pairs, activated);
        type("nihcma"); CHECK(first() == "倪好嘛");
        key(FcitxKey_Delete); CHECK(state->pinyin.userInput() == "nihcma");
        CHECK(first() != "倪好嘛");
    }
}
void checkEncoding(const std::filesystem::path &file, const char *model) {
    Frequencies words{{"bei'jing\t北京", 2}, {"a'gu\tA股", 3}, {"san'hao\t3号", 4},
                      {"ai'zhu'shou\tAI助手", 6}, {"iphone'shou'ji\tiPhone手机", 2},
                      {"b'j\t北京", 1}, {"xiao\t😊", 1}};
    Lexicon lexicon;
    lexicon.open(file, words);
    lexicon.pause(true);
    Core core(&lexicon);
    Request request;
    request.settings = settingsFor(Config{});
    request.settings.model = model;
    request.pinyin = "beijing";
    CHECK(!core.infer(request).candidates.empty());
    CHECK(lexicon.progress().encoded == 0);
    CHECK(lexicon.change("san'hao", "3号", 0));
    CHECK(lexicon.change("ni'hao", "你好", 2));
    lexicon.pause(false);
    auto wait = [&](int total, int encoded) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        for (;;) {
            auto p = lexicon.progress();
            CHECK(!lexicon.failed());
            if (p.total == total && p.pending == 0) {
                CHECK(p.encoded == encoded && p.unsupported == total - encoded);
                break;
            }
            CHECK(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };
    wait(7, 3);
    CHECK(lexicon.change("san'hao", "3号", 4));
    wait(8, 4);
    CHECK(!core.infer(request).candidates.empty());
    // Reload with a different session width while the lexicon is attached.
    request.settings.contextJson = R"({"schema_version":"1.0","beam_size":2})";
    CHECK(core.infer(request).beamSize == 2);
    CHECK(lexicon.progress().encoded == 4);
    auto pairs = request;
    pairs.explicitSyllables = true;
    pairs.pinyin = "bwjk";
    pairs.syllables = {{0, 2, {"bei"}}, {2, 4, {"jing"}}};
    pairs.settings.engineJson = settingsFor(Config{}, true).engineJson;
    auto result = core.infer(pairs);
    CHECK(!result.usedSegmentation && !result.candidates.empty());
    CHECK(core.infer(request).usedSegmentation);
    CHECK(lexicon.progress().encoded == 4);
    lexicon.invalidateModel();
    CHECK(lexicon.progress().total == 0);
    CHECK(!lexicon.attach(nullptr, nullptr, request.settings.modelRevision));
    request.settings.modelRevision = lexicon.revision();
    // A failed bind must be retried by the next request without changing settings.
    CHECK(!lexicon.attach(nullptr, nullptr, request.settings.modelRevision));
    CHECK(lexicon.failed());
    CHECK(core.infer(request).beamSize == 2);
    wait(8, 4);
    CHECK(!lexicon.failed());
    if (auto *other = std::getenv("PHONO_TEST_ALTERNATE_MODEL_DIR")) {
        for (auto *path : {static_cast<const char *>(other), model}) {
            lexicon.invalidateModel();
            request.settings.modelRevision = lexicon.revision();
            request.settings.model = path;
            CHECK(core.infer(request).beamSize == 2);
            wait(8, 4);
        }
    }
}
int main(int argc, char **argv) {
    try {
        const auto file = std::filesystem::path(std::getenv("XDG_DATA_HOME")) / "fcitx5/phono/user.sqlite3";
        if (argc == 2) {
            if (std::string(argv[1]) == "--seed") {
                Frequencies words{{"ai'zhu'shou\tAI助手", 91}};
                Lexicon lexicon;
                lexicon.open(file, words);
            } else if (std::string(argv[1]) == "--rollback") run(8);
            else if (std::string(argv[1]) == "--confirmed") run(8, 1);
            else if (std::string(argv[1]) == "--overwrite") run(9);
            else if (std::string(argv[1]) == "--migrate") {
                Frequencies words;
                Lexicon lexicon;
                lexicon.open(file, words);
                Core core(&lexicon);
                Request request;
                request.settings = settingsFor(Config{});
                request.settings.model = std::getenv("PHONO_TEST_MODEL_DIR");
                request.pinyin = "beijing";
                CHECK(!core.infer(request).candidates.empty());
                const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                while (lexicon.progress().encoded != 2) {
                    CHECK(!lexicon.failed() && std::chrono::steady_clock::now() < limit);
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
            } else return 2;
            return 0;
        }
        auto read = [&] {
            Frequencies words;
            Lexicon db;
            db.open(file, words);
            return words;
        };
        const auto legacy = file.parent_path() / "learning.json";
        std::filesystem::remove(legacy);
        std::filesystem::remove(file);
        std::filesystem::create_directories(file.parent_path());
        { std::ofstream out(legacy);
          out << R"({"selections":{"ai'zhu'shou\tAI助手":5,"iphone'shou'ji\tiPhone手机":2,"a'gu\tA股":4,"san'hao\t3号":3,"oops":7,"a''b\t噪声":1}})"; }
        run(7);
        run(10);
        CHECK(read().size() == 3 && read().at("ai'zhu'shou\tAI助手") == 6);
        std::filesystem::remove(legacy);
        std::filesystem::remove(file);
        if (const auto *model = std::getenv("PHONO_TEST_MODEL_DIR"); model && *model) {
            checkEncoding(file, model);
            CHECK(read().size() == 8);
            std::filesystem::remove(file);
        }
        for (int scenario = 0; scenario < 5; ++scenario) {
            run(6, scenario);
            if (scenario == 0 || scenario == 3) {
                const auto words = read();
                CHECK(words.size() == 1 && words.at("ni'hao'ma\t倪豪马") == 1);
            } else if (std::filesystem::exists(file)) {
                CHECK(read().empty());
            }
            std::filesystem::remove(file);
        }
        // A small isolated dictionary makes user/model/English collisions
        // deterministic for both pinyin and shuangpin in the existing matrix.
        const auto english = file.parent_path() / "english.tsv";
        std::filesystem::create_directories(file.parent_path());
        { std::ofstream out(english); out << "nihcma 35\nnihaoma 35\n"; }
        for (int scenario = 0; scenario < 16; ++scenario) {
            run(5, scenario);
            { const auto data = read();
              CHECK(data.size() == ((scenario & 2) ? 0 : 1)); }
            std::filesystem::remove(file);
        }
        std::filesystem::remove(english);
        for (int scenario = 0; scenario < 8; ++scenario) {
            run(4, scenario);
            std::filesystem::remove(file);
        }
        std::filesystem::remove(file);
        run(3);
        std::filesystem::remove(file);
        run(0);
        { const auto data = read();
          CHECK(data.at("ni'hao'ma\t倪好嘛") == 2);
          CHECK(data.size() == 1); }
        run(1);
        { CHECK(read().empty()); }
        run(2);
        { CHECK(read().empty()); }
    } catch (const std::exception &e) { std::cerr << e.what() << '\n'; return 1; }
}
