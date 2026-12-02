#pragma once
#include <array>
#include <cmath>

namespace endfield_map {
// World X/Z. The zero vector means the source did not supply a horizontal direction.
struct HorizontalDirection {
    float x = 0, z = 0;
    static HorizontalDirection from(float x, float z) {
        float n = std::hypot(x, z);
        if (!std::isfinite(n) || n < .001f)
            return {};
        return {x / n, z / n};
    }
    bool known() const {
        float squared = x * x + z * z;
        return squared > .99f && squared < 1.01f;
    }
    bool operator==(const HorizontalDirection &) const = default;
};
struct CameraAxes {
    std::array<float, 3> right{}, up{};
};
} // namespace endfield_map
