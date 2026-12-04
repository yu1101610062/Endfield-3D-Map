#pragma once
#include <cstdint>
#include <string>
#include <string_view>
namespace endfield_map {
// Static map resources belong to a scene, not to the current party member's
// Unity object. Temporary absence, menus and same-map respawns retain the epoch.
class SceneEpoch {
    std::string identity;
    std::uint64_t value = 0;

  public:
    std::uint64_t current() const {
        return value;
    }
    std::uint64_t observe(std::string_view scene) {
        if (!scene.empty() && (!value || identity != scene)) {
            identity = scene;
            ++value;
        }
        return value;
    }
};
} // namespace endfield_map
