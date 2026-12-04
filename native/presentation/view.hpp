#pragma once
#include "assets/scene.hpp"
#include "directions.hpp"
#include <cmath>
#include <algorithm>
#include <optional>

namespace endfield_map::presentation {
using assets::Point;
constexpr float min_orbit_zoom = .5f, max_orbit_zoom = 6.f;
struct Quaternion {
    float w = 1, x = 0, y = 0, z = 0;
};
inline Quaternion normalized(Quaternion q) {
    auto n = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    if (!std::isfinite(n) || n < 1e-10f)
        return {};
    q.w /= n;
    q.x /= n;
    q.y /= n;
    q.z /= n;
    return q;
}
inline Quaternion multiply(Quaternion a, Quaternion b) {
    return normalized(
        {a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
         a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w});
}
inline Quaternion drag_rotation(Quaternion start, float dx, float dy, float width, float height) {
    if (width <= 0 || height <= 0)
        return start;
    auto x = dx / width, y = dy / height, d = std::hypot(x, y);
    if (d < 1e-10f)
        return start;
    auto half = 3.14159265358979323846f * d * .5f, s = std::sin(half) / d;
    // The orbit's internal X row points to screen left, and its Y row points up.
    return multiply({std::cos(half), y * s, -x * s, 0}, start);
}
inline Point add(Point a, Point b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
inline Point sub(Point a, Point b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
inline Point mul(Point a, float n) {
    return {a.x * n, a.y * n, a.z * n};
}
inline float dot(Point a, Point b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
struct Basis {
    Point right, up, forward;
};
constexpr Basis top_basis(bool inverse) {
    return inverse ? Basis{{0, 0, 1}, {-1, 0, 0}, {0, 1, 0}} : Basis{{1, 0, 0}, {0, 0, 1}, {0, 1, 0}};
}
// A vertical section with world +X on the right and +Y up is viewed from world -Z.
constexpr Basis section_basis{{1, 0, 0}, {0, 1, 0}, {0, 0, -1}};
inline Basis iso_basis(Quaternion q) {
    q = normalized(q);
    const auto [w, x, y, z] = q;
    const Basis base{{.70710678f, 0, -.70710678f}, {-.5f, .70710678f, -.5f}, {.5f, .70710678f, .5f}};
    auto row = [&](float a, float b, float c) {
        return add(add(mul(base.right, a), mul(base.up, b)), mul(base.forward, c));
    };
    // forward points toward the eye. In Unity world coordinates, screen right is
    // forward x up. Reflect the output row after rotation to preserve saved orbit angles.
    return {mul(row(1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)), -1.f),
            row(2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)),
            row(2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y))};
}
enum class HeadingMark { unknown, arrow, toward, away };
struct ProjectedHeading {
    HeadingMark mark;
    float x = 0, y = 0; // unit vector in screen pixels for an arrow
};
inline ProjectedHeading project_heading(Basis basis, HorizontalDirection heading) {
    if (!heading.known())
        return {HeadingMark::unknown};
    Point world{heading.x, 0, heading.z};
    float x = dot(world, basis.right), y = -dot(world, basis.up);
    float length = std::hypot(x, y);
    if (length < .12f)
        return {dot(world, basis.forward) >= 0 ? HeadingMark::toward : HeadingMark::away};
    return {HeadingMark::arrow, x / length, y / length};
}
struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    bool contains(float px, float py) const {
        return px >= x && py >= y && px < x + w && py < y + h;
    }
};
struct View {
    Rect rect;
    Basis basis;
    Point center;
    float scale = 1, depth = 1000, height_band = 80;
    std::optional<float> main_floor{};
    std::array<float, 2> project(Point p) const {
        auto d = sub(p, center);
        return {rect.x + rect.w * .5f + dot(basis.right, d) * scale,
                rect.y + rect.h * .5f - dot(basis.up, d) * scale};
    }
    void pan(float dx, float dy) {
        center = add(center, add(mul(basis.right, -dx / scale), mul(basis.up, dy / scale)));
    }
    void zoom_at(float x, float y, float ratio) {
        auto dx = (x - rect.x - rect.w * .5f) / scale, dy = -(y - rect.y - rect.h * .5f) / scale;
        center = add(center, mul(add(mul(basis.right, dx), mul(basis.up, dy)), 1 - 1 / ratio));
        scale *= ratio;
    }
    std::array<float, 16> matrix(Rect target, float opacity, int mode = 0) const {
        auto a = mul(basis.right, scale * 2 / target.w), b = mul(basis.up, scale * 2 / target.h),
             c = mul(basis.forward, -1 / depth);
        return {a.x,
                a.y,
                a.z,
                (rect.x + rect.w * .5f - target.x) * 2 / target.w - 1 - dot(a, center),
                b.x,
                b.y,
                b.z,
                1 - (rect.y + rect.h * .5f - target.y) * 2 / target.h - dot(b, center),
                c.x,
                c.y,
                c.z,
                .5f - dot(c, center),
                opacity,
                float(mode),
                mode == 0 ? main_floor.value_or(0.f) : mode == 3 ? center.y : center.z,
                mode == 0 ? (main_floor ? 2.25f : 0.f) : mode == 3 ? height_band : 80.f};
    }
};
struct Orbit {
    Quaternion orientation;
    float zoom = 1;
    Point center, last_player;
    bool initialized = false;
    View view(Rect rect, float density) const {
        return {rect, iso_basis(orientation), center, density * zoom, 2000};
    }
    void observe(Point player) {
        if (!initialized || dot(sub(player, last_player), sub(player, last_player)) > .0009f)
            center = player;
        last_player = player;
        initialized = true;
    }
};
} // namespace endfield_map::presentation
