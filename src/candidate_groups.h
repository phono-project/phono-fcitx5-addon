#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace phono_fcitx {
enum class Source { Model, Native, English, Literal };
struct Action {
    Source source;
    size_t index;
    std::string userKey{};
};
struct Hit {
    std::string text;
    size_t consumed;
    Action action;
};
struct SourceHits {
    std::string id;
    int weight;
    std::vector<Hit> hits{};
};
// Source order is the tie breaker. Selection and deletion are independent.
std::vector<Action> rankCandidates(const std::vector<SourceHits> &sources);
} // namespace phono_fcitx
