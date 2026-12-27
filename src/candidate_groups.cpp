#include "candidate_groups.h"
#include <phono_api.h>
#include <nlohmann/json.hpp>
#include <memory>
#include <stdexcept>
#include <set>

namespace phono_fcitx {
std::vector<Action> rankCandidates(const std::vector<SourceHits> &sources) {
    using nlohmann::json;
    // A zero-weight last source can only append new candidates. Avoid a JSON
    // round trip for the hundreds of libime alternatives on short inputs.
    const bool nativeTail = !sources.empty() && sources.back().id == "native" && !sources.back().weight;
    std::set<std::pair<std::string, size_t>> seen;
    // Exact and prefix matches are two weights for the same user source.
    // Only the best (frequency-sorted) reading of a given effect may contribute.
    std::set<std::pair<std::string, size_t>> personal;
    auto input = json::array();
    std::vector<const Action *> actions;
    for (const auto &source : sources) {
        if (nativeTail && &source == &sources.back()) break;
        auto hits = json::array();
        for (const auto &hit : source.hits) {
            if ((source.id == "user" || source.id == "prefix") &&
                !personal.emplace(hit.text, hit.consumed).second) continue;
            if (nativeTail) seen.emplace(hit.text, hit.consumed);
            // Empty commits are valid for struck-out input. Reserve a distinct
            // effect for them since the core requires nonempty display text.
            auto effect = std::to_string(hit.consumed);
            if (hit.text.empty()) effect += ":delete";
            hits.push_back({{"text", hit.text.empty() ? "-" : hit.text}, {"effect", effect},
                            {"action", actions.size()}, {"rank", hits.size()}});
            actions.push_back(&hit.action);
        }
        input.push_back({{"id", source.id}, {"weight", source.weight}, {"hits", std::move(hits)}});
    }
    std::vector<Action> result;
    if (!actions.empty()) {
        const json policy{{"policy_version", "1.0"}, {"sources", std::move(input)}};
        char *raw = nullptr;
        if (phono_candidates_rank(policy.dump().c_str(), &raw) != PHONO_OK)
            throw std::runtime_error("Invalid candidate policy");
        std::unique_ptr<char, decltype(&phono_free)> buffer(raw, phono_free);
        for (const auto &group : json::parse(raw)) {
            Action selected{};
            bool first = true;
            std::string key;
            for (const auto &e : group.at("evidence")) {
                const auto &action = *actions.at(e.at("action").get<size_t>());
                if (key.empty()) key = action.userKey;
                if (first || (action.source == Source::Model && selected.source != Source::Model))
                    selected = action;
                first = false;
            }
            selected.userKey = std::move(key);
            result.push_back(std::move(selected));
        }
    }
    if (nativeTail) {
        for (const auto &hit : sources.back().hits)
            if (seen.emplace(hit.text, hit.consumed).second) result.push_back(hit.action);
    }
    return result;
}
} // namespace phono_fcitx
