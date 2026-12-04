#pragma once
#include "assets/scene.hpp"
#include <optional>
#include <span>

namespace endfield_map::traversal {
struct AirWall {
    float x0, z0, x1, z1, low, high;
    std::uint32_t id, flags; // bit 0: default on, bit 1: conditional
};
enum class Gait { run, sprint };
struct Jump {
    Gait gait;
    float seconds, distance, reach;
    bool needs_check = false;
};
// Default dry-ground movement profile. Horizontal reach is an estimate, not an engine query.
struct Movement {
    float height = 2.1f, gravity = 40, falling_gravity = 38, apex_time = .1f;
    float run_speed = 5, sprint_speed = 7, run_accel = 40, sprint_accel = 60;
    float run_start = 6, sprint_start = 9, run_air = 4.75f, sprint_air = 6.5f, decel = 5;
    float body_radius = .35f, body_height = 1.66f;
    float max_falling_speed = 80;
    float falling_time(float distance) const;
    float fallen_distance(float seconds) const;
    float runup(Gait gait) const;
    float reach(Gait gait, float seconds) const;
    std::optional<Jump> plan(assets::Point a, assets::Point b, std::span<const AirWall> walls) const;
};
} // namespace endfield_map::traversal
