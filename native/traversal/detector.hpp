#pragma once
#include "auto_camera/terrain.hpp"
#include "jump.hpp"
#include <memory>
#include <filesystem>
#include <deque>
#include <optional>

namespace endfield_map::traversal {
using assets::Point;
struct Box {
    Point low, high;
};
enum class Support { unknown, unmatched, surface, container, mushroom };
struct Assist {
    Point cap, landing;
    Jump first, second;
    bool needs_check;
};
// A version-bound set of known static solids, independent of the support window.
// Coverage describes the export extent, not proof that all shapes/live hazards were decoded.
struct Obstacles {
    Point center;
    float radius, half_height;
    auto_camera::Terrain terrain;
};
struct Surfaces {
    Point center;
    float radius, half_height;
    std::vector<Box> containers;
    auto_camera::Terrain terrain;
    std::vector<Point> caps{};
    std::vector<AirWall> walls{};
    Movement motion{};
    std::shared_ptr<const Obstacles> obstacles{};
    std::optional<Assist> candidate(Point feet) const;
    Support support(Point feet) const;
    std::optional<Point> nearby_top(Point feet) const;
    bool beyond_box(Point approach, Point upper, Point landing) const;
};
// Optional, version-bound offline collision window. Never required for motion recognition.
std::shared_ptr<const Surfaces> load_window(const std::filesystem::path &, const assets::Json &metadata);
// Prefer traversal/<resource version>/<scene>.bin, then the legacy single-scene file.
std::shared_ptr<const Surfaces> load_scene(const std::filesystem::path &directory, const assets::Json &metadata);

struct Contact {
    Point position{};
    Support support = Support::unknown;
    std::uint64_t detected_ms = 0;
};
struct Crossing {
    // Approach, intermediate foothold, upper platform, landing beyond it.
    std::array<Contact, 4> contacts{};
    unsigned count = 0;
};
class Detector {
  public:
    void observe(Point, std::uint64_t ms, const Surfaces * = nullptr);
    const Crossing &result() const {
        return path;
    }
    std::optional<Point> nearby() const {
        return top;
    }
    const Crossing *suggestion() const;
    std::optional<Assist> assist() const {
        return pending;
    }
    void interrupt();
    void reset();

  private:
    struct Sample {
        Point p;
        std::uint64_t ms;
    };
    std::deque<Sample> recent;
    std::optional<Sample> base;
    std::optional<Point> top;
    std::optional<Assist> pending;
    std::optional<Sample> scan;
    Crossing path;
    std::vector<Crossing> observed;
    float max_rise_speed = 0;
    void settle(Sample, const Surfaces *);
};
} // namespace endfield_map::traversal
