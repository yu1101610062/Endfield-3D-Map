#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "interaction_region.hpp"

namespace endfield_map::mechanisms {
struct Position {
    float x = 0, y = 0, z = 0;
};
enum class Availability : std::uint8_t { unknown, closed, open, blocked };
enum class TriState : std::int8_t { unknown = -1, no = 0, yes = 1 };
struct DeviceState {
    std::uint64_t id = 0;
    Availability availability = Availability::unknown;
    TriState can_activate = TriState::unknown;
    bool permanent_unlock = false;
    int raw_state = -1;
    std::string evidence; // diagnostic only; not part of semantic revision
    std::vector<int> available_stops; // validated lift floor mask; empty means no per-floor observation
    bool manual_puzzle = false; // reversible local action, never a permanent unlock
    std::string manual_action;
};
inline bool stops_open(const DeviceState &state, const std::array<int, 2> &stops) {
    if (state.available_stops.empty()) return true;
    for (int stop : stops)
        if (stop < 0 || std::size_t(stop) >= state.available_stops.size() || state.available_stops[stop] != 1)
            return false;
    return true;
}
struct Control {
    std::uint64_t id = 0, target = 0;
    Position position{}; // verified physical interaction point, not a remote target
    TriState can_activate = TriState::unknown;
    bool permanent_unlock = false;
    std::string evidence; // diagnostic only; planned activation is not physical open state
    bool manual_puzzle = false;
    std::vector<InteractionRegion> regions;
};
// Immutable, scene-scoped observations. Missing entries remain unknown. A null
// snapshot is reserved for offline geometry-only diagnostics and legacy tests;
// production supplies a non-null snapshot even before the first successful read.
// revision changes on semantic changes, never just because another poll ran.
struct Snapshot {
    std::string scene;
    std::uint64_t generation = 0, revision = 0, received_ms = 0;
    bool stale = false; // expiry fallback is distinct from a fresh semantic revision
    std::vector<DeviceState> devices;
    std::vector<Control> controls;
};
} // namespace endfield_map::mechanisms
