#include "jump.hpp"
#include <algorithm>
#include <cmath>

namespace endfield_map::traversal {
float Movement::falling_time(float distance) const {
    float transition = max_falling_speed * max_falling_speed / (2 * falling_gravity);
    return distance <= transition
               ? std::sqrt(2 * distance / falling_gravity)
               : max_falling_speed / falling_gravity + (distance - transition) / max_falling_speed;
}
float Movement::fallen_distance(float seconds) const {
    float accelerated = std::min(seconds, max_falling_speed / falling_gravity);
    return .5f * falling_gravity * accelerated * accelerated + max_falling_speed * (seconds - accelerated);
}
float Movement::runup(Gait gait) const {
    return gait == Gait::sprint ? sprint_speed * sprint_speed / (2 * sprint_accel)
                                : run_speed * run_speed / (2 * run_accel);
}

float Movement::reach(Gait gait, float time) const {
    // Model carried launch speed decaying towards the sustained in-air speed under forward input.
    const bool sprint = gait == Gait::sprint;
    const float start = sprint ? sprint_start : run_start, air = sprint ? sprint_air : run_air;
    const float decay = std::min(time, (start - air) / decel);
    return start * decay - .5f * decel * decay * decay + air * (time - decay);
}

std::optional<Jump> Movement::plan(assets::Point a, assets::Point b, std::span<const AirWall> walls) const {
    float dy = b.y - a.y, dx = b.x - a.x, dz = b.z - a.z;
    if (dy > height || dy < 0)
        return {}; // Downward traversal needs separate fall/hazard checks.
    float up = std::sqrt(2 * height / gravity), down = up + apex_time;
    float time = down + std::sqrt(2 * (height - dy) / falling_gravity);
    float distance = std::hypot(dx, dz);
    auto gait = distance <= reach(Gait::run, time) ? Gait::run : Gait::sprint;
    float limit = reach(gait, time);
    if (!(distance > 0 && distance <= limit))
        return {};
    Jump jump{gait, time, distance, limit};
    auto y = [&](float t) {
        float left = std::max(0.f, up - t), right = std::max(0.f, t - down);
        return a.y + height - .5f * (gravity * left * left + falling_gravity * right * right);
    };
    const float radius = body_radius + .06f;
    for (const auto &w : walls) {
        if (w.high < a.y || w.low > a.y + height + body_height + .06f)
            continue;
        float ex = w.x1 - w.x0, ez = w.z1 - w.z0, len = std::hypot(ex, ez);
        float u = len > 0 ? ex / len : 1, v = len > 0 ? ez / len : 0;
        float lo = 0, hi = 1;
        // Clip the horizontal trace to the finite wall expanded by the character radius.
        auto clip = [&](float x, float d, float end) {
            if (std::abs(d) < 1e-6f)
                return x >= -radius && x <= end + radius;
            float s = (-radius - x) / d, t = (end + radius - x) / d;
            lo = std::max(lo, std::min(s, t));
            hi = std::min(hi, std::max(s, t));
            return lo <= hi;
        };
        float x = a.x - w.x0, z = a.z - w.z0;
        if (!clip(x * u + z * v, dx * u + dz * v, len) || !clip(z * u - x * v, dz * u - dx * v, 0))
            continue;
        // Cover both uniform translation and the faster start of the decelerating jump.
        float first = 0, last = time * hi, upper = time * lo;
        for (int i = 0; i < 14; ++i) {
            float mid = (first + upper) * .5f;
            if (reach(gait, mid) < lo * limit)
                first = mid;
            else
                upper = mid;
        }
        float y0 = y(first), y1 = y(last);
        float head = (first <= down && last >= up ? a.y + height : std::max(y0, y1)) + body_height + .06f;
        if (std::min(y0, y1) > w.high || head < w.low)
            continue;
        if (w.flags == 1)
            return {};
        jump.needs_check = true; // Conditional or default-off wall. Never assume its live state.
    }
    return jump;
}
} // namespace endfield_map::traversal
