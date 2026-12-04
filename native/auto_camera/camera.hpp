#pragma once
#include "terrain.hpp"
#include <optional>

namespace endfield_map::auto_camera {
constexpr float rad = .01745329252f;
constexpr float ground_low = 16 * rad, ground_normal = 24 * rad, ground_high = 32 * rad;
constexpr float air_low = 18 * rad, air_high = 36 * rad;
constexpr float min_detail_ratio = 1.25f;
struct Viewport {
    float width, height, density; // density is pixels per world unit at 1x
    bool operator==(const Viewport &) const = default;
};
float initial_zoom(Viewport view);
struct DetailFrame {
    float world_width = 55, height_band = 14, min_ratio = 1.6f;
    float reference_radius = 0;
    NearbyLevels levels{};
    int vertical_direction = 0;
};
presentation::Rect inset_rect(presentation::Rect model);
std::optional<presentation::View> detail_view(presentation::Rect inset, float overview_scale, Point player,
                                              CameraAxes axes, DetailFrame frame);
class DetailFollow {
  public:
    void track(presentation::View &view, Point feet, float seconds);

  private:
    Point center{}, last{};
    bool initialized = false;
};
struct Shot {
    float yaw = 45 * rad, pitch = ground_normal, zoom = 1;
    DetailFrame detail{};
};
presentation::Quaternion orientation(Shot shot);
struct Pose {
    presentation::Quaternion orientation = auto_camera::orientation({});
    float zoom = 1;
    DetailFrame detail{};
    static Pose start(presentation::Quaternion manual, float zoom);
    void approach(std::optional<Shot> goal, float seconds);
    Shot seed() const;
    presentation::Orbit at(Point player) const {
        return {orientation, zoom, player, player, true};
    }
};

// Keep the user's temporary orbit separate from the automatic camera, which continues tracking the terrain.
class Inspection {
  public:
    presentation::Orbit &edit(presentation::Orbit automatic, Point player);
    presentation::Orbit display(presentation::Orbit automatic) const;
    void advance(Point player, float seconds, bool editing = false);
    void resume();
    bool holding() const {
        return held;
    }

  private:
    static constexpr float return_seconds = .4f;
    presentation::Orbit manual{};
    Point anchor{};
    float elapsed = return_seconds;
    bool held = false, moved = false;
};

class Planner {
  public:
    explicit Planner(Shot initial = {}) : target(initial) {}
    Shot update(const Terrain &, Point player, double seconds, Viewport, std::optional<Shot> displayed = {});
    bool airborne() const {
        return in_air && travel.direction == 0;
    }
    Hit ground() const {
        return support;
    }
    Hit forecast() const {
        return predicted;
    }

  private:
    struct VerticalTravel {
        Point origin{};
        double since = -1;
        float last_rate = 0;
        int intervals = 0, direction = 0;
        void observe(Point feet, double time);
    } travel;
    Shot target;
    Hit support, takeoff, predicted;
    std::optional<Point> landing_anchor;
    Point last_player{}, velocity{}, evaluated_player{};
    bool initialized = false, in_air = false, evaluated = false;
    double last_time = 0, last_evaluation = 0, lost_since = -1, contact_since = -1, pending_since = 0;
    double last_turn = -10;
    float evaluated_speed = 0;
    Viewport evaluated_view{};
    std::optional<Shot> pending;
    void evaluate(const Terrain &, Point, double, Viewport, bool transition, Shot displayed);
};
} // namespace endfield_map::auto_camera
