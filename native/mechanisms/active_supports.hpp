#pragma once
#include "state.hpp"
#include "assets/scene.hpp"
#include <algorithm>
#include <map>

namespace endfield_map::mechanisms {
// Navigation and presentation must select the same currently confirmed form.
// Planned unlocks, missing observations and conflicting states are not ground.
inline std::vector<std::uint64_t> active_support_ids(
    const std::string &scene, std::uint64_t generation,
    const std::vector<assets::SupportPatch> &patches, const Snapshot *snapshot) {
    std::vector<std::uint64_t> result;
    if (!snapshot || snapshot->stale || snapshot->scene != scene || snapshot->generation != generation)
        return result;
    std::map<std::uint64_t, Availability> states;
    for (const auto &d : snapshot->devices) {
        auto [it, fresh] = states.emplace(d.id, d.availability);
        if (!fresh && it->second != d.availability)
            it->second = Availability::unknown;
    }
    for (const auto &patch : patches)
        if (patch.id && states.contains(patch.id) && states.at(patch.id) == Availability::open)
            result.push_back(patch.id);
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}
} // namespace endfield_map::mechanisms
