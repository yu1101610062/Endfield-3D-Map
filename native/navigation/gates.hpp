#pragma once
#include "assets/scene.hpp"
#include <algorithm>
#include <cmath>

namespace endfield_map::navigation {
struct GatePlane {
    assets::Point normal;
    float offset;
};
inline float gate_dot(assets::Point a, assets::Point b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
inline std::array<GatePlane, 6> gate_planes(const assets::DoorVolume &box, float radius, float height) {
    std::array<GatePlane, 6> out;
    for (int i = 0; i < 3; ++i) {
        auto axis = box.axes[i];
        float extent = std::sqrt(gate_dot(axis, axis));
        assets::Point n{axis.x / extent, axis.y / extent, axis.z / extent};
        // Minkowski bound of a vertical body capsule; coordinates describe feet.
        float pad = radius + std::abs(n.y) * std::max(0.f, height * .5f - radius);
        float center = gate_dot(n, box.center) - n.y * height * .5f;
        out[i * 2] = {n, center + extent + pad};
        out[i * 2 + 1] = {{-n.x, -n.y, -n.z}, -center + extent + pad};
    }
    return out;
}
inline bool crosses_gate(const std::array<GatePlane, 6> &planes, assets::Point a, assets::Point b) {
    float lo = 0, hi = 1;
    for (auto p : planes) {
        float x = gate_dot(p.normal, a) - p.offset;
        float d = gate_dot(p.normal, {b.x - a.x, b.y - a.y, b.z - a.z});
        if (std::abs(d) < 1e-7f) {
            if (x > -.0001f)
                return false;
        } else if (d > 0)
            hi = std::min(hi, -x / d);
        else
            lo = std::max(lo, -x / d);
        if (lo > hi - .00001f)
            return false;
    }
    return true;
}
inline std::pair<std::vector<assets::Point>, std::vector<assets::Point>>
split_gate_polygon(const std::vector<assets::Point> &poly, GatePlane plane) {
    std::pair<std::vector<assets::Point>, std::vector<assets::Point>> out;
    for (size_t i = 0; i < poly.size(); ++i) {
        auto a = poly[i], b = poly[(i + 1) % poly.size()];
        float x = gate_dot(plane.normal, a) - plane.offset, y = gate_dot(plane.normal, b) - plane.offset;
        if (x <= .0001f)
            out.first.push_back(a);
        if (x >= -.0001f)
            out.second.push_back(a);
        if ((x < -.0001f && y > .0001f) || (x > .0001f && y < -.0001f)) {
            float t = x / (x - y);
            assets::Point p{a.x + t * (b.x - a.x), a.y + t * (b.y - a.y), a.z + t * (b.z - a.z)};
            out.first.push_back(p);
            out.second.push_back(p);
        }
    }
    return out;
}
} // namespace endfield_map::navigation
