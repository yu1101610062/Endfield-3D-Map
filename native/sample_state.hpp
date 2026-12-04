#pragma once
#include "directions.hpp"
#include "tracking.hpp"
#include <cstdint>
#include <cstring>
#include <cmath>
#include <type_traits>
namespace endfield_map {
// Fixed-width snapshot. No managed pointer, STL container or ownership crosses
// the sampler/render/worker boundary. Unknown state is distinct from false.
struct SampleState {
    std::uint64_t sequence = 0, generation = 0, received_ms = 0, frame = 0;
    double game_time = 0;
    float x = 0, y = 0, z = 0;
    HorizontalDirection facing{};
    CameraAxes camera{};
    std::uint64_t camera_ms = 0;
    std::int32_t tier = -1, tier_index = -1;
    std::int8_t main_hud = -1;
    std::uint8_t valid = 0, source = 0, reserved = 0;
    char scene[64]{}, map[64]{};
    TrackingTarget target{};
};
static_assert(std::is_trivially_copyable_v<SampleState>);
inline bool valid_sample(const SampleState &s) {
    return s.valid <= 1 && s.main_hud >= -1 && s.main_hud <= 1 && s.tier >= -1 && std::isfinite(s.x) &&
           std::isfinite(s.y) && std::isfinite(s.z) && std::memchr(s.scene, 0, sizeof(s.scene)) &&
           std::memchr(s.map, 0, sizeof(s.map)) && valid_target(s.target);
}
} // namespace endfield_map
