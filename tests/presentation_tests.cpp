#include "presentation.h"
#include "candidate_groups.h"
#include "english.h"
#include <sstream>
#include "check.h"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <iostream>

using namespace phono_fcitx;
using nlohmann::json;

namespace {
std::string display(const CandidatePresentation &value) {
    std::string result;
    for (const auto &piece : value.pieces) result += piece.text;
    return result;
}
void checkPresentation(const std::string &candidate,
                       const std::vector<InvalidInput> &invalid,
                       const std::string &shown) {
    const auto pass = presentCandidate(candidate, invalid, InvalidInputPolicy::PassThrough);
    CHECK(display(pass) == shown);
    CHECK(pass.committed == shown);
    for (const auto &piece : pass.pieces) CHECK(!piece.deleted);
    const auto remove = presentCandidate(candidate, invalid, InvalidInputPolicy::Delete);
    CHECK(display(remove) == shown);
    CHECK(remove.committed == candidate);
    std::string kept, deleted;
    for (const auto &piece : remove.pieces) {
        if (piece.deleted) deleted += piece.text;
        else kept += piece.text;
    }
    CHECK(kept == remove.committed);
    std::string expectedDeleted;
    auto sorted = invalid;
    std::stable_sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) {
        return a.begin < b.begin;
    });
    for (const auto &range : sorted) expectedDeleted += range.text;
    CHECK(deleted == expectedDeleted);
}
json document(const std::string &input, const std::vector<std::string> &segments,
              json invalid, json events = json::array()) {
    return { {"input", input}, {"segments", segments},
             {"invalid_ranges", std::move(invalid)},
             {"normalization_events", std::move(events)} };
}
void checkRange(const InvalidInput &value, size_t begin, size_t end,
                size_t beforeSyllable, const std::string &text) {
    CHECK(value.begin == begin);
    CHECK(value.end == end);
    CHECK(value.beforeSyllable == beforeSyllable);
    CHECK(value.text == text);
}
} // namespace

int main() {
    try {
        auto ranked = rankCandidates({
            {"user", 40, {{"云", 3, {Source::Native, 12, "yun\t云"}}, {"你好", 5, {Source::Native, 8, "ni'hao\t你好"}}}},
            {"model", 100, {{"您好", 5, {Source::Model, 0}}, {"你好", 5, {Source::Model, 1}}}},
            {"native", 0, {{"你好", 3, {Source::Native, 7}}, {"你好", 5, {Source::Native, 8}}}}
        });
        CHECK(ranked.size() == 4);
        CHECK(ranked[0].source == Source::Model && ranked[0].index == 1 && ranked[0].userKey == "ni'hao\t你好");
        CHECK(ranked[1].source == Source::Model && ranked[1].index == 0);
        CHECK(ranked[2].index == 12 && ranked[3].index == 7);
        // The same text/effect can have two readings, but only one user bonus.
        for (int nativeWeight : {0, 1}) {
            auto overlap = rankCandidates({
                {"user", 60, {{"行", 4, {Source::Native, 3, "xing\t行"}}}},
                {"model", 100, {{"星", 4, {Source::Model, 0}}}},
                {"prefix", 55, {{"行", 4, {Source::Native, 4, "hang\t行"}}}},
                {"native", nativeWeight, {{"行", 4, {Source::Native, 3}}}}
            });
            CHECK(overlap.size() == 2 && overlap[0].source == Source::Model);
            CHECK(overlap[1].userKey == "xing\t行" && overlap[1].index == 3);
        }
        EnglishDictionary english;
        std::istringstream words("hello 35\nworld 35\nhi 35\n");
        english.load(words);
        CHECK(english.match("helloo", 6, 1).empty());
        CHECK(english.match("helloo", 5, 1) == std::vector<std::string>{"hello"});
        CHECK(english.match("Hello", 4) == std::vector<std::string>{"Hello"});
        CHECK(english.match("hell", 4) == std::vector<std::string>{"hello"});
        CHECK(english.match("Hllo", 4) == std::vector<std::string>{"Hello"});
        CHECK(english.match("WORLX", 4) == std::vector<std::string>{"WORLD"});
        CHECK(english.match("healo", 4) == std::vector<std::string>{"hello"});
        CHECK(english.match("helol", 4).empty()); // a transposition costs two edits
        CHECK(english.match("helol", 4, 2) == std::vector<std::string>{"hello"});
        CHECK(english.match("hell", 4, 0).empty());
        CHECK(english.match("hi", 4).empty());
        CHECK(english.match("hel'lo", 4).empty());
        // Compare metric pruning with an independent full-matrix oracle.
        const std::vector<std::string> vocabulary{"a", "ab", "ac", "ba", "abc", "cab", "baba", "cabb", "abcab"};
        std::stringstream fixture;
        for (const auto &word : vocabulary) fixture << word << " 35\n";
        english.load(fixture);
        auto fullDistance = [](const std::string &a, const std::string &b) {
            std::vector<std::vector<int>> matrix(a.size() + 1, std::vector<int>(b.size() + 1));
            for (size_t i = 0; i <= a.size(); ++i) matrix[i][0] = i;
            for (size_t j = 0; j <= b.size(); ++j) matrix[0][j] = j;
            for (size_t i = 1; i <= a.size(); ++i) for (size_t j = 1; j <= b.size(); ++j)
                matrix[i][j] = std::min({matrix[i - 1][j] + 1, matrix[i][j - 1] + 1,
                    matrix[i - 1][j - 1] + (a[i - 1] != b[j - 1])});
            return matrix.back().back();
        };
        for (const auto &query : {"a", "bb", "ca", "caba", "babab", "xxxx", "abcac"})
            for (int radius = 0; radius <= 3; ++radius) {
                std::pair<int, std::string> best{100, ""};
                for (const auto &word : vocabulary) best = std::min(best, std::pair{fullDistance(query, word), word});
                const auto expected = best.first <= radius ? std::vector{best.second} : std::vector<std::string>{};
                CHECK(english.match(query, 1, radius) == expected);
            }
        checkPresentation("你好", {}, "你好");
        checkPresentation("你好", {{0, 1, 0, "i"}}, "i你好");
        checkPresentation("你好", {{2, 3, 1, "u"}}, "你u好");
        checkPresentation("你好", {{5, 6, 2, "v"}}, "你好v");
        checkPresentation("你好", {{0, 1, 0, "i"}, {3, 7, 1, "🙂"}, {10, 11, 2, "v"}}, "i你🙂好v");
        checkPresentation("你🙂好", {{2, 5, 1, "字"}}, "你字🙂好");
        checkPresentation("", {{0, 3, 0, "uiv"}}, "uiv");
        // A decoder returning fewer characters still preserves trailing raw
        // input. Spans at the same boundary remain in original source order.
        checkPresentation("你", {{6, 7, 4, "u"}, {2, 3, 1, "#"}, {3, 4, 1, "!"}}, "你#!u");
        const auto struck = presentCandidate("你好", {{2, 3, 1, "u"}}, InvalidInputPolicy::Delete);
        CHECK(struck.pieces.size() == 3);
        CHECK(struck.pieces[0].text == "你" && !struck.pieces[0].deleted);
        CHECK(struck.pieces[1].text == "u" && struck.pieces[1].deleted);
        CHECK(struck.pieces[2].text == "好" && !struck.pieces[2].deleted);

        const auto prefix = invalidFromSegmentation(document("iNI", {"ni"},
            json::array({{{"begin", 0}, {"end", 1}, {"text", "i"}}})));
        CHECK(prefix.size() == 1); checkRange(prefix[0], 0, 1, 0, "i");
        const auto middle = invalidFromSegmentation(document("NIiHAO", {"ni", "hao"},
            json::array({{{"begin", 2}, {"end", 3}, {"text", "i"}}})));
        CHECK(middle.size() == 1); checkRange(middle[0], 2, 3, 1, "i");
        const auto suffix = invalidFromSegmentation(document("NIi", {"ni"},
            json::array({{{"begin", 2}, {"end", 3}, {"text", "i"}}})));
        CHECK(suffix.size() == 1); checkRange(suffix[0], 2, 3, 1, "i");
        const auto allInvalid = invalidFromSegmentation(document("uiv", {},
            json::array({{{"begin", 0}, {"end", 3}, {"text", "uiv"}}})));
        CHECK(allInvalid.size() == 1); checkRange(allInvalid[0], 0, 3, 0, "uiv");

        // Uppercasing and v->u are byte-preserving normalizations. Separators
        // and non-pinyin UTF-8 input are removed when counting token positions.
        const auto normalized = invalidFromSegmentation(document("JVAN'🙂NI#HAO", {"juan", "ni", "hao"},
            json::array({{{"begin", 5}, {"end", 9}, {"text", "🙂"}},
                         {{"begin", 11}, {"end", 12}, {"text", "#"}}}),
            json::array({{{"type", "ascii_lowercase"}, {"begin", 0}, {"end", 4}},
                         {{"type", "v_to_u"}, {"begin", 1}, {"end", 2}},
                         {{"type", "forced_boundary"}, {"begin", 4}, {"end", 5}},
                         {{"type", "invalid_deleted"}, {"begin", 5}, {"end", 9}},
                         {{"type", "invalid_deleted"}, {"begin", 11}, {"end", 12}}})));
        CHECK(normalized.size() == 2);
        checkRange(normalized[0], 5, 9, 1, "🙂");
        checkRange(normalized[1], 11, 12, 2, "#");
        checkPresentation("卷你好", normalized, "卷🙂你#好");
        const auto boundaries = invalidFromSegmentation(document("'ni'#!'hao'v", {"ni", "hao"},
            json::array({{{"begin", 4}, {"end", 6}, {"text", "#!"}},
                         {{"begin", 11}, {"end", 12}, {"text", "v"}}}),
            json::array({{{"type", "forced_boundary"}, {"begin", 0}, {"end", 1}},
                         {{"type", "forced_boundary"}, {"begin", 3}, {"end", 4}},
                         {{"type", "forced_boundary"}, {"begin", 6}, {"end", 7}},
                         {{"type", "forced_boundary"}, {"begin", 10}, {"end", 11}}})));
        CHECK(boundaries.size() == 2);
        checkRange(boundaries[0], 4, 6, 1, "#!");
        checkRange(boundaries[1], 11, 12, 2, "v");
        checkPresentation("你好", boundaries, "你#!好v");

    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
