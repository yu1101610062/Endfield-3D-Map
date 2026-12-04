#pragma once
#include "camera.hpp"

namespace endfield_map::auto_camera {
// Only a physical track can be approached halfway along it. A jump or
// switch line passing near the player on another floor is not an entrance.
inline float connection_distance(const assets::Connection &link, Point player) {
    float best = std::numeric_limits<float>::max();
    auto consider = [&](Point p) {
        auto d = sub(p, player);
        best = std::min(best, dot(d, d));
    };
    for (Point p : link.points)
        consider(p);
    for (auto &button : link.buttons)
        consider(button.position);
    if (link.kind == "bridge") {
        for (const auto &face : link.deck)
            for (unsigned i = 0; i < face.count; ++i) {
                auto a = face.points[i], axis = sub(face.points[(i + 1) % face.count], a);
                float t = dot(sub(player, a), axis) / std::max(.0001f, dot(axis, axis));
                consider(add(a, mul(axis, std::clamp(t, 0.f, 1.f))));
            }
    }
    if (link.kind == "lift" || link.kind == "platform" || link.kind == "rope") {
        for (size_t i = 1; i < link.points.size(); ++i) {
            auto a = link.points[i - 1], axis = sub(link.points[i], a);
            float t = dot(sub(player, a), axis) / std::max(.0001f, dot(axis, axis));
            consider(add(a, mul(axis, std::clamp(t, 0.f, 1.f))));
        }
    }
    return std::sqrt(best);
}

// Fit nearby endpoints before pose smoothing. Keep the terrain shot's
// orientation and a readable scale even for very long vertical lifts.
inline void fit_connections(Shot &shot, Viewport panel, Point player,
                            std::span<const assets::Connection> links) {
    if (links.empty())
        return;
    auto basis = presentation::iso_basis(orientation(shot));
    float zoom = shot.zoom;
    for (auto &link : links) {
        float distance = connection_distance(link, player);
        if (distance >= 12.f)
            continue;
        float fit = shot.zoom;
        auto include = [&](Point p) {
            Point d = sub(p, player);
            float x = std::abs(dot(d, basis.right)), y = std::abs(dot(d, basis.up));
            fit = std::min({fit, panel.width * .42f / (panel.density * std::max(.1f, x)),
                            panel.height * .39f / (panel.density * std::max(.1f, y))});
        };
        for (auto p : link.points)
            include(p);
        for (auto &b : link.buttons)
            include(b.position);
        float weight = std::clamp((12.f - distance) / 7.f, 0.f, 1.f);
        zoom = std::min(zoom, std::lerp(shot.zoom, std::max(shot.zoom * .76f, fit), weight));
    }
    shot.zoom = std::max(presentation::min_orbit_zoom, zoom);
}
} // namespace endfield_map::auto_camera
