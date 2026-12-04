#pragma once
#include "view.hpp"

namespace endfield_map::presentation {
using ScreenPoint = std::array<float, 2>;
inline std::array<ScreenPoint, 8> project_axes(const View &view, Point player) {
    // The three bits choose the player's X, Y and Z instead of zero.
    std::array<ScreenPoint, 8> box{};
    for (int mask = 0; mask < 8; ++mask)
        box[mask] = view.project({mask & 1 ? player.x : 0, mask & 2 ? player.y : 0, mask & 4 ? player.z : 0});
    return box;
}
// Clip before tessellating dashes: the world origin may be kilometres away.
inline bool clip_guide(Rect r, ScreenPoint &a, ScreenPoint &b) {
    float start = 0, end = 1;
    for (int i = 0; i < 2; ++i) {
        float low = i ? r.y : r.x, high = low + (i ? r.h : r.w);
        float delta = b[i] - a[i];
        if (std::abs(delta) < .0001f) {
            if (a[i] < low || a[i] > high)
                return false;
            continue;
        }
        float t0 = (low - a[i]) / delta, t1 = (high - a[i]) / delta;
        start = std::max(start, std::min(t0, t1));
        end = std::min(end, std::max(t0, t1));
    }
    if (start >= end)
        return false;
    for (int i = 0; i < 2; ++i) {
        float x = a[i];
        a[i] = std::lerp(x, b[i], start);
        b[i] = std::lerp(x, b[i], end);
    }
    return true;
}
} // namespace endfield_map::presentation
