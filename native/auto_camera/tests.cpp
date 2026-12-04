#include "camera.hpp"
#include "connections.hpp"
#include "worker.hpp"
#include <iostream>

using namespace endfield_map::auto_camera;
using namespace endfield_map::presentation;
using endfield_map::assets::Vertex;
void replay(const std::filesystem::path &root, const std::string &scene_id);
namespace {
void check(bool condition, const char *what) {
    if (!condition)
        throw std::runtime_error(what);
}
void rectangle(std::vector<Vertex> &v, int x0, int x1, int z0, int z1, float y, float slope = 0) {
    auto point = [&](int x, int z) { return Point{float(x), y + slope * (x - x0), float(z)}; };
    for (int x = x0; x < x1; x += 2)
        for (int z = z0; z < z1; z += 2) {
            auto a = point(x, z), b = point(x + 2, z), c = point(x + 2, z + 2), d = point(x, z + 2);
            for (auto p : {a, b, c, a, c, d})
                v.push_back({p, 0});
        }
}
constexpr Viewport panel{340, 205, 1.3f};
void collision_bounds() {
    Terrain empty({});
    check(!empty.overlaps_bounds({-1, -1, -1}, {1, 1, 1}), "empty collision tree overlaps a query");
    std::vector<Vertex> thin{{{3, 0, -5}, 0}, {{3, 5, -5}, 0}, {{3, 5, 5}, 0},
                             {{3, 0, -5}, 0}, {{3, 5, 5}, 0},  {{3, 0, 5}, 0}};
    Terrain wall({}, thin);
    check(!wall.overlaps_bounds({10, 1, -1}, {11, 2, 1}), "distant empty box retained collision work");
    check(wall.intersects_segment({2, 1, 0}, {4, 1, 0}) &&
              wall.overlaps_bounds({2.9f, .9f, -.1f}, {3.1f, 1.1f, .1f}),
          "broad phase lost a zero-thickness wall crossing the body box");
    check(wall.overlaps_bounds({3.0005f, 1, 0}, {3.0005f, 1, 0}),
          "broad phase uses less node-bound expansion than the precise tracer");

    std::vector<Vertex> huge{{{100, -100, -1000}, 0}, {{100, 100, -1000}, 0}, {{100, 0, 1000}, 0}};
    Terrain crossing({}, huge);
    check(crossing.intersects_segment({99, 0, 500}, {101, 0, 500}) &&
              crossing.overlaps_bounds({99.9f, -.1f, 499.9f}, {100.1f, .1f, 500.1f}),
          "large triangle crossing a box was lost because all vertices lie outside it");

    std::vector<Vertex> separated;
    for (int side : {-1, 1})
        for (int i = 0; i < 6; ++i)
            for (auto p : {Point{side * 20.f, -2, -2}, Point{side * 20.f, 2, -2}, Point{side * 20.f, 0, 2}})
                separated.push_back({p, 0});
    Terrain hollow({}, separated);
    check(!hollow.overlaps_bounds({-1, -1, -1}, {1, 1, 1}),
          "empty space inside the root box must be rejected by child bounds");
}
void connection_framing() {
    using endfield_map::assets::Connection;
    Connection lift{"lift", 1, 0, {{0, 0, 0}, {0, 110, 0}}, {{2, {8, 0, 0}, 0, true}}};
    check(connection_distance(lift, {0, 55, 0}) == 0, "lost the lift between floors");
    check(connection_distance(lift, {8, 0, 0}) == 0, "lift button not treated as an entrance");
    Connection signal{"control", 3, 4, {{-40, 0, 0}, {40, 0, 0}}};
    check(connection_distance(signal, {}) == 40, "control line became a walkable track");
    Shot shot{.5f, ground_normal, 4};
    fit_connections(shot, panel, {}, std::span(&signal, 1));
    check(shot.zoom == 4, "distant controls changed the shot");
    fit_connections(shot, panel, {}, std::span(&lift, 1));
    check(shot.zoom >= 3 && shot.zoom < 4 && shot.yaw == .5f && shot.pitch == ground_normal,
          "nearby lift lost scale or rotated the camera");
    Shot far_shot{.5f, ground_normal, 4};
    fit_connections(far_shot, panel, {0, 0, 20}, std::span(&lift, 1));
    check(far_shot.zoom == 4, "remote lift changed the shot");
}
void geometry_and_framing() {
    std::vector<Vertex> vertices;
    rectangle(vertices, -140, 160, -4, 4, 0);
    rectangle(vertices, -4, 4, 4, 60, 0);
    rectangle(vertices, -35, 25, 0, 18, 10);
    Terrain terrain(vertices);
    Point feet{0, 0, 0};
    auto floor = terrain.below(feet, .4f, 2);
    check(floor && std::abs(floor.point.y) < .01f, "selected a bridge above the player");
    auto overhead = terrain.adjacent_level(feet);
    check(overhead && std::abs(overhead.point.y - 10) < .01f,
          "overpass missing from screen-overlap comparison");
    auto local = terrain.around(floor, 45, {});
    bool left = false, right = false, fork = false;
    for (auto f : local.focus) {
        check(f.point.y < 1, "connected search crossed a floor through empty space");
        left |= f.point.x < -12;
        right |= f.point.x > 12;
        fork |= f.point.z > 12;
    }
    check(left && right && fork, "missed a reachable branch at a three-way junction");
    check(local.exits >= 3, "junction density did not identify three entrances");
    check(!terrain.visible(feet, iso_basis({}).forward), "test bridge should occlude the default view");
    Planner controller;
    Pose pose;
    Shot shot;
    for (int i = 0; i < 90; ++i) {
        shot = controller.update(terrain, feet, i / 30., panel);
        pose.approach(shot, 1.f / 30);
    }
    check(terrain.visible(feet, iso_basis(pose.orientation).forward),
          "camera did not uncover the lower path");
    auto still = shot;
    for (int i = 90; i < 170; ++i)
        shot = controller.update(terrain, feet, i / 30., panel);
    check(shot.yaw == still.yaw && shot.zoom == still.zoom, "camera hunted while standing still");
    auto compact = controller.update(terrain, feet, 169 / 30., {180, 120, 1.3f});
    check(compact.zoom < still.zoom, "resizing the viewport did not recompute fit");

    Planner running;
    auto initial = running.update(terrain, {-100, 0, 0}, 0, panel);
    for (int i = 1; i <= 120; ++i)
        shot = running.update(terrain, {-100 + i * .3f, 0, 0}, i / 30., panel);
    check(shot.zoom < initial.zoom * .85f, "a sustained run did not expand the look-ahead");
    auto duplicate = running.update(terrain, {-64, 0, 0}, 4, panel);
    check(duplicate.zoom == shot.zoom && duplicate.pitch == shot.pitch,
          "duplicate sample advanced the camera");
    auto coords =
        View{{20, 10, 340, 205}, iso_basis(pose.orientation), feet, pose.zoom * 1.3f, 2000}.project(feet);
    check(coords[0] == 190 && coords[1] == 112.5f, "automatic framing moved the player off centre");
}
void stacked_framing() {
    constexpr Viewport large{666, 422, 1.51f};
    check(initial_zoom(large) > 3 && initial_zoom(large) > initial_zoom(panel),
          "first frame did not fit the local neighbourhood");
    std::vector<Vertex> v;
    rectangle(v, -60, 60, -6, 6, 0);
    auto flat = Planner{}.update(Terrain(v), {}, 0, large);
    rectangle(v, -18, 18, -18, 18, -16);
    rectangle(v, -18, 18, -18, 18, 34);
    Terrain layered(v);
    auto crowded = Planner{}.update(layered, {}, 0, large);
    check(crowded.zoom > flat.zoom * 1.5f && crowded.zoom > initial_zoom(large) * 1.25f,
          "multi-storey framing left the current deck too small");
    check(crowded.pitch <= ground_high && crowded.pitch >= ground_low,
          "stacked floor forced a top-down view");
    auto local = layered.around(layered.below({}, .4f, 1), 42, {});
    check(local.crowding == 1 && !local.layers.empty(), "missed layers outside the short probe range");
}
void vertical_preference() {
    // Hold the heading along a straight road. A lower deck should change
    // only the pitch, while an overpass in the sightline must veto it.
    std::vector<Vertex> surfaces;
    rectangle(surfaces, -48, 48, -4, 4, 0);
    Shot initial{0, ground_normal, 1};
    Terrain plain(surfaces);
    auto open = Planner(initial).update(plain, {}, 0, panel);
    rectangle(surfaces, -48, 48, -8, 8, -12);
    Terrain stack(surfaces);
    Planner planner(initial);
    auto profile = planner.update(stack, {}, 0, panel);
    check(std::abs(open.pitch - ground_normal) < .001f && profile.pitch < open.pitch - 2 * rad &&
              std::abs(profile.yaw - open.yaw) < .001f,
          "a clear lower deck did not favour a side view at the same heading");
    for (int i = 1; i <= 120; ++i) {
        auto held = planner.update(stack, {}, i / 30., panel);
        check(held.pitch == profile.pitch && held.yaw == profile.yaw, "stationary profile hunted");
    }
    auto restored = Planner(profile).update(plain, {}, 0, panel);
    check(std::abs(restored.pitch - ground_normal) < .001f, "side-view bias persisted on flat ground");
    auto partial = surfaces;
    // A narrow lip crosses the ray to the player, clear of the approaches.
    rectangle(partial, -1, 1, 14, 16, 5.3f);
    Terrain lip(partial);
    auto intermediate = Planner(initial).update(lip, {}, 0, panel);
    check(!lip.visible({}, iso_basis(orientation(profile)).forward) && intermediate.pitch > profile.pitch &&
              intermediate.pitch < open.pitch &&
              lip.visible({}, iso_basis(orientation(intermediate)).forward),
          "no intermediate pitch when only the lowest view was occluded");
    rectangle(surfaces, -48, 48, 12, 20, 5.3f);
    Terrain blocked(surfaces);
    check(!blocked.visible({}, iso_basis(orientation(profile)).forward) &&
              blocked.visible({}, iso_basis(orientation(open)).forward),
          "test overpass must cover only the shallow sightline");
    auto safe = Planner(initial).update(blocked, {}, 0, panel);
    check(blocked.visible({}, iso_basis(orientation(safe)).forward),
          "side-view preference hid the player's feet");
}
void floor_highlight() {
    std::vector<Vertex> vertices;
    rectangle(vertices, -10, 10, -4, 4, 0);
    rectangle(vertices, -6, 6, -8, 8, 6);
    rectangle(vertices, -6, 6, -8, 8, -8);
    rectangle(vertices, 12, 16, -4, 4, 0);
    rectangle(vertices, -10, 10, 4, 10, 0, 0);
    Terrain terrain(vertices);
    Hit feet = terrain.below({}, .4f, 1);
    auto patch = terrain.floor_patch(feet);
    check(patch.covers(feet) && !patch.outline.empty() && !patch.fill.empty(), "missing current floor");
    check(!patch.covers(terrain.below({0, 6, 0}, .4f, 1)), "highlight persisted on a new storey");
    for (auto &triangle : patch.fill)
        for (auto p : triangle)
            check(p.y == 0 && p.x <= 10, "highlight spilled across a gap or onto a stacked deck");
    auto [up, down] = terrain.stacked_levels(feet.point);
    check(up && down && up.point.y == 6 && down.point.y == -8, "incorrect signed upper and lower references");
    check(terrain.floor_patch({}).fill.empty(), "invented a patch without support");
    std::vector<Vertex> floors;
    for (int y : {12, -8, 0, 6, 6}) {
        auto begin = floors.size();
        rectangle(floors, -4, 4, -4, 4, float(y));
        for (auto i = begin; i < floors.size(); ++i)
            floors[i].color = 0xff408000u + unsigned(y + 8);
    }
    Terrain stack(floors, vertices);
    auto column = stack.floor_column({0, 4, 0});
    check(column.crossings.size() == 4, "duplicate seams or side skirts counted as storeys");
    float last = -INFINITY;
    for (auto crossing : column.crossings) {
        check(crossing.y > last && crossing.color == 0xff408000u + unsigned(crossing.y + 8),
              "lost a floor colour or sorted crossings incorrectly");
        last = crossing.y;
    }
    check(stack.floor_column({20, 0, 20}).crossings.empty(), "invented a crossing outside the deck");
    vertices.clear();
    rectangle(vertices, -10, 10, -4, 4, -10, 1);
    Terrain ramp(vertices);
    auto slope = ramp.floor_patch(ramp.below({}, .4f, 1));
    check(!slope.fill.empty(), "lost the patch on a ramp");
    for (auto &triangle : slope.fill)
        for (auto p : triangle)
            check(std::abs(p.y) <= 2.251f, "ramp highlighted a distant level");
}
void jumping() {
    std::vector<Vertex> vertices;
    rectangle(vertices, -40, 0, -6, 6, 18);
    rectangle(vertices, -40, 100, -20, 20, 0);
    rectangle(vertices, 2, 6, -4, 4, 9);
    rectangle(vertices, 20, 40, 20, 26, 0, .5f);
    Terrain terrain(vertices);
    for (float vx : {4.f, 9.f}) {
        Point start{-.7f, 18, 0};
        auto hope = terrain.landing(start, {vx, 2, 0});
        float height = vx < 5 ? 9.f : 0.f;
        check(hope && std::abs(hope.point.y - height) < .02f,
              "prediction skipped the first platform on this arc");
        Planner controller;
        for (int i = 0; i < 12; ++i)
            controller.update(terrain, start, i / 30., panel);
        bool airborne = false, forecast_lower = false;
        float stop = (2.f + std::sqrt(4.f + 40.f * (18 - height))) / 20.f;
        for (int i = 0; i < 75; ++i) {
            float t = std::min(i / 30.f, stop);
            Point p{start.x + vx * t, std::max(height, 18 + 2 * t - 10 * t * t), 0};
            auto shot = controller.update(terrain, p, .4 + i / 30., panel);
            check(!shot.detail.vertical_direction, "ballistic jump mistaken for a moving platform");
            airborne |= controller.airborne();
            forecast_lower |= controller.airborne() && controller.forecast() &&
                              std::abs(controller.forecast().point.y - height) < .1f;
        }
        check(airborne && forecast_lower, "airborne transition or lower forecast missing");
        check(!controller.airborne() && controller.ground() &&
                  std::abs(controller.ground().point.y - height) < .02f,
              "landing stayed attached to a different floor");
    }
    // Change direction in the air after an intermediate landing has already been forecast.
    Planner steering;
    bool forecast_middle = false;
    for (int i = 0; i < 90; ++i) {
        float t = std::min(i / 30.f, 1.4454f);
        Point p{-.7f + 4 * t, std::max(0.f, 18 + 2 * t - 10 * t * t), std::max(0.f, t - .55f) * 12};
        steering.update(terrain, p, i / 30., panel);
        forecast_middle |= steering.airborne() && steering.forecast() && steering.forecast().point.y > 8;
    }
    check(forecast_middle && !steering.airborne() && std::abs(steering.ground().point.y) < .02f,
          "steering midair did not supersede the provisional landing");
    for (int i = 0; i < 75; ++i) {
        float x = 21 + i * .23f;
        steering.update(terrain, {x, (x - 20) * .5f, 23}, 4 + i / 30., panel);
        check(!steering.airborne(), "ascending a continuous ramp was mistaken for a jump");
    }
    steering.update(terrain, {-20, 18, 0}, 7, panel);
    check(steering.ground() && std::abs(steering.ground().point.y - 18) < .02f,
          "teleport retained the old contact");
    Terrain empty({});
    Planner missing;
    auto shot = missing.update(empty, {0, 100, 0}, 0, panel);
    check(std::isfinite(shot.zoom) && !missing.forecast(), "missing geometry produced an invented landing");
}
void vertical_travel() {
    // An open shaft with offset landings. The moving deck is absent from the
    // mesh and the nearest mid-shaft reference lies outside the normal air band.
    std::vector<Vertex> vertices;
    rectangle(vertices, -18, -2, -6, 6, 0);
    rectangle(vertices, 2, 18, -6, 6, 64);
    Terrain shaft(vertices);
    auto refs = shaft.nearby_levels({0, 32, 0});
    check(refs.above && refs.below && refs.above.point.y == 64 && refs.below.point.y == 0,
          "shaft did not find the offset landings");
    auto empty = Terrain({}).nearby_levels({});
    check(!empty.above && !empty.below, "missing mesh invented a floor reference");
    for (int sign : {-1, 1}) {
        Planner planner;
        Pose pose;
        float initial = sign > 0 ? 0.f : 64.f;
        int frames = 0, referenced = 0;
        auto inset = inset_rect({0, 0, panel.width, panel.height});
        double t = 0;
        auto advance = [&](Point feet) {
            auto shot = planner.update(shaft, feet, t, panel, pose.seed());
            pose.approach(shot, 1.f / 30);
            t += 1. / 30;
            return shot;
        };
        for (int i = 0; i < 20; ++i)
            advance({-4.f * sign, initial, 0});
        for (int i = 0; i <= 480; ++i) {
            float seconds = i / 30.f;
            Point p{0, initial + sign * seconds * 4, 0};
            auto shot = advance(p);
            if (seconds < 1 || seconds > 15)
                continue;
            check(shot.detail.vertical_direction == sign && !planner.airborne() && !planner.forecast() &&
                      !planner.ground(),
                  "moving deck latched onto an unrelated static floor");
            ++frames;
            float c = std::cos(seconds), s = std::sin(seconds);
            auto lens = detail_view(inset, pose.zoom * panel.density, p,
                                    {{c, 0, s}, {-.5f * s, .8660254f, .5f * c}}, pose.detail);
            check(lens && dot(lens->basis.right, {c, 0, s}) > .99999f,
                  "shaft framing rotated the local axes");
            check(lens->scale >= pose.zoom * panel.density * min_detail_ratio,
                  "detail view lost its magnification on a moving deck");
            int count = 0;
            for (auto ref : {pose.detail.levels.above, pose.detail.levels.below}) {
                if (!ref)
                    continue;
                auto xy = lens->project(ref.point);
                if (lens->rect.contains(xy[0], xy[1]) && std::abs(ref.point.y - p.y) <= lens->height_band &&
                    std::abs(dot(sub(ref.point, p), lens->basis.forward)) < lens->depth * .5f)
                    ++count;
            }
            if (i == 240)
                check(count == 2, "mid-shaft camera clipped one of the two distant landings");
            referenced += count > 0;
        }
        check(referenced == frames, "lost all floor references during steady vertical travel");
        for (int i = 0; i < 60; ++i)
            advance({4.f * sign, 64 - initial, 0});
        check(planner.ground() && !pose.detail.vertical_direction && pose.detail.reference_radius < .15f &&
                  pose.detail.height_band < 15,
              "leaving the platform did not restore ordinary detail framing");
        std::cout << "Simulated shaft " << (sign > 0 ? "up" : "down")
                  << ", frames with a mapped reference in view " << referenced << "/" << frames << '\n';
    }
    // Even a slowly descending platform passes through the contact tolerance
    // for several frames. It must not stick to a crossed floor.
    rectangle(vertices, -4, 4, -4, 4, 32);
    Terrain crossing(vertices);
    Planner slow;
    for (int i = 0; i <= 120; ++i) {
        auto goal = slow.update(crossing, {0, 36 - 2 * i / 30.f, 0}, i / 30., panel);
        if (i > 30)
            check(goal.detail.vertical_direction == -1 && !slow.ground(),
                  "latched onto a pass-through floor");
    }
    auto reset = slow.update(crossing, {12, 64, 0}, 7, panel);
    check(slow.ground() && !reset.detail.vertical_direction && !reset.detail.levels.above,
          "teleport retained a shaft reference");
}

void landing_continuity() {
    std::vector<Vertex> surfaces;
    rectangle(surfaces, -60, 60, -4, 4, 0);
    Terrain terrain(surfaces);
    // Arrive looking down the corridor. The route scorer normally prefers a
    // side view, but the present landing is already readable.
    Pose pose;
    pose.orientation = orientation({90 * rad, ground_normal, 1});
    Planner planner(pose.seed());
    for (int i = 0; i <= 105; ++i) {
        float t = i / 30.f;
        Point p{0, std::max(0.f, 18 - 10 * t * t), 0};
        pose.approach(planner.update(terrain, p, t, panel, pose.seed()), 1.f / 30);
        check(dot(iso_basis(pose.orientation).right, iso_basis(orientation({90 * rad})).right) > .9999f,
              "an unobstructed drop unnecessarily turned the overview");
    }
    check(planner.ground() && !planner.airborne(), "drop ended without reacquiring the ground");

    // A bridge blocks the initial ray on landing. A slight change of pitch
    // clears it, so keeping the starting yaw is preferable to orbiting around.
    rectangle(surfaces, -40, 40, 12, 16, 6);
    Terrain bridge(surfaces);
    pose = {};
    pose.orientation = orientation({0, ground_normal, 1});
    planner = Planner(pose.seed());
    check(!bridge.visible({}, iso_basis(pose.orientation).forward), "test bridge missed the starting ray");
    for (int i = 0; i <= 90; ++i) {
        float t = i / 30.f;
        Point p{0, std::max(0.f, 10 - 10 * t * t), 0};
        pose.approach(planner.update(bridge, p, t, panel, pose.seed()), 1.f / 30);
    }
    check(bridge.visible({}, iso_basis(pose.orientation).forward) && std::abs(pose.seed().yaw) < 16 * rad,
          "failed to uncover the landing with a small correction");
}

void motion_limits() {
    Pose pose;
    Shot goal{205 * rad, 26 * rad, .5f};
    float last_zoom = pose.zoom;
    auto old = pose.orientation;
    pose.approach(goal, .033f);
    auto q = pose.orientation;
    float cosine = std::abs(old.w * q.w + old.x * q.x + old.y * q.y + old.z * q.z);
    check(2 * std::acos(std::min(1.f, cosine)) < 1.84f * rad, "camera exceeded its angular speed limit");
    check(std::abs(iso_basis(q).right.y) < .0001f, "automatic turn rolled the map");
    check(std::abs(std::log(pose.zoom / last_zoom)) <= .029f, "camera exceeded its zoom speed limit");
    for (int i = 0; i < 450; ++i)
        pose.approach(goal, .033f);
    auto out = pose.seed();
    check(std::cos(out.yaw - goal.yaw) > .999f && std::abs(out.pitch - goal.pitch) < .002f &&
              std::abs(out.zoom - goal.zoom) < .001f,
          "pose failed to converge in world axes");
}

void game_relative_view() {
    using endfield_map::CameraAxes;
    Rect panel_rect{20, 40, 486, 307};
    auto inset = inset_rect(panel_rect);
    check(panel_rect.contains(inset.x, inset.y) && !inset.contains(263, 193),
          "detail covers the centred player");
    Shot steep{.8f, 69 * rad, 2};
    Pose pose = Pose::start(orientation(steep), 2);
    check(std::abs(std::asin(iso_basis(pose.orientation).forward.y) - ground_normal) < .001f,
          "steep saved orbit leaked into startup");
    std::vector<Vertex> floor;
    rectangle(floor, -20, 20, -20, 20, 0);
    Terrain terrain(floor);
    auto shot = Planner(steep).update(terrain, {}, 0, panel);
    check(shot.pitch >= ground_low && shot.pitch <= ground_high, "steep ground overview");
    for (float degrees : {0.f, 180.f, 90.f, 270.f, 179.9f, -179.9f}) {
        float c = std::cos(degrees * rad), s = std::sin(degrees * rad);
        CameraAxes camera{{c, 0, s}, {-.5f * s, .8660254f, .5f * c}};
        auto lens = detail_view(inset, 2, {}, camera, pose.detail);
        check(lens.has_value(), "missing inset for a valid game camera");
        Point right{c, 0, s}, up{-.5f * s, .8660254f, .5f * c};
        auto center = lens->project({}), left = lens->project(mul(right, -1)), ahead = lens->project(up);
        check(dot(lens->basis.right, right) > .99999f && dot(lens->basis.up, up) > .99999f &&
                  left[0] < center[0] && std::abs(left[1] - center[1]) < .001f && ahead[1] < center[1],
              "inset failed to follow the exact game axes on the first frame of a turn");
    }
    CameraAxes rolled{{.8660254f, .5f, 0}, {-.5f, .8660254f, 0}};
    auto tilted = detail_view(inset, 2, {}, rolled, {});
    check(tilted && std::abs(tilted->basis.right.y - .5f) < .0001f, "game roll lost");
    for (float turn : {0.f, 90.f, 180.f, 270.f}) {
        float c = std::cos(turn * rad), s = std::sin(turn * rad);
        CameraAxes axes{{c, 0, s}, {-.5f * s, .8660254f, .5f * c}};
        auto lens = *detail_view(inset, 2, {}, axes, {});
        DetailFollow follow;
        follow.track(lens, {}, 1.f / 60);
        Point left{-c, 0, -s};
        follow.track(lens, left, 1.f / 60);
        auto x = lens.project(left)[0], middle = inset.x + inset.w * .5f;
        check(x < middle - 1 && x > middle - inset.w * .11f,
              "left strafe did not visibly move the inset dot left");
        for (int i = 0; i < 120; ++i)
            follow.track(lens, left, 1.f / 60);
        check(std::abs(lens.project(left)[0] - middle) < .01f, "the inset did not settle after stopping");
        left.y -= 12;
        follow.track(lens, left, 1.f / 60);
        check(lens.center.y == left.y, "inset remained on the departure floor");
    }
    check(!detail_view(inset, 2, {}, {}, {}) && !detail_view(inset, 2, {}, {{1, 0, 0}, {1, 0, 0}}, {}),
          "fabricated axes when the game camera was unavailable");
}

void complexity_zoom() {
    std::vector<Vertex> flats;
    rectangle(flats, -100, 100, -4, 4, 0);
    auto fork = flats, bridge = flats;
    rectangle(fork, -4, 4, 4, 65, 0);
    rectangle(bridge, -10, 10, -38, 38, 8);
    auto settled = [&](const Terrain &terrain) {
        Pose pose;
        Planner planner;
        for (int i = 0; i <= 90; ++i) {
            Point p{-12.f + i * 4.f / 30, 0, 0};
            pose.approach(planner.update(terrain, p, i / 30., panel), 1.f / 30);
        }
        auto inset = inset_rect({0, 0, panel.width, panel.height});
        auto lens =
            detail_view(inset, pose.zoom * panel.density, {}, {{1, 0, 0}, {0, .8660254f, .5f}}, pose.detail);
        return std::array{pose.zoom, lens->scale / panel.density, lens->height_band};
    };
    auto straight = settled(Terrain(flats)), junction = settled(Terrain(fork)),
         layered = settled(Terrain(bridge));
    for (auto complex : {junction, layered})
        check(complex[0] > straight[0] * 1.14f && complex[1] > straight[1] * 1.45f,
              "complex ground at equal speed did not magnify both views");
    check(layered[2] < 8 && straight[2] > 10, "inset kept the bridge in front of the player's floor");
    std::cout << "4 m/s synthetic straight / fork / overpass, overview zoom " << straight[0] << " / "
              << junction[0] << " / " << layered[0] << ", inset zoom " << straight[1] << " / " << junction[1]
              << " / " << layered[1] << '\n';
}

void temporary_inspection() {
    Point feet{8, 5, -4};
    Pose camera;
    Inspection inspection;
    auto same_view = [](Orbit a, Orbit b) {
        auto first = iso_basis(a.orientation), second = iso_basis(b.orientation);
        return length(sub(a.center, b.center)) < .0001f && std::abs(a.zoom - b.zoom) < .0001f &&
               dot(first.right, second.right) > .99999f && dot(first.up, second.up) > .99999f;
    };
    auto original = camera.at(feet);
    auto &edited = inspection.edit(original, feet);
    check(same_view(edited, original), "inspection did not start from the displayed automatic view");
    edited.orientation = drag_rotation(edited.orientation, -90, 150, 340, 205);
    auto view = edited.view({0, 0, 340, 205}, 1.3f);
    view.pan(50, -20);
    view.zoom_at(260, 80, 1.6f);
    edited.zoom *= 1.6f;
    edited.center = view.center;
    Orbit held = edited;
    for (int i = 0; i < 900; ++i) {
        camera.approach(Shot{i % 2 ? 1.f : -1.f, ground_normal, 1}, .033f);
        auto jitter = add(feet, {0, .025f * std::sin(float(i)), 0});
        inspection.advance(jitter, .033f);
        check(inspection.holding() && same_view(inspection.display(camera.at(jitter)), held),
              "standing, turning or position jitter cancelled the manual inspection");
    }
    for (int i = 1; i <= 4; ++i)
        inspection.advance(add(feet, {i * .09f, 0, 0}), .016f);
    auto walked = add(feet, {.36f, 0, 0});
    auto target = camera.at(walked), returning = inspection.display(target);
    check(!inspection.holding() && !same_view(returning, held) && !same_view(returning, target),
          "walking did not smoothly release the temporary orbit");
    check(same_view(inspection.edit(target, walked), returning), "grabbing a returning camera caused a cut");
    // The feet move during a held drag, then stop before mouse-up. Restore as soon as the gesture ends.
    auto lower = add(walked, {0, -.6f, 0});
    inspection.advance(lower, 1, true);
    inspection.edit(camera.at(lower), lower);
    inspection.advance(lower, .033f, true);
    check(inspection.holding(), "a vertical drop took control away during an active drag");
    inspection.advance(lower, .016f);
    check(!inspection.holding(), "mouse release ignored a vertical drop during the gesture");
    inspection.advance(lower, .45f);
    check(same_view(inspection.display(camera.at(lower)), camera.at(lower)),
          "did not recenter or restore zoom");
    inspection.edit(camera.at(lower), lower).zoom = 2;
    inspection.resume();
    inspection.advance(lower, .45f);
    check(same_view(inspection.display(camera.at(lower)), camera.at(lower)), "explicit resume failed");
}

void worker_lifecycle() {
    using endfield_map::assets::RenderMesh;
    auto corridor = std::make_shared<RenderMesh>();
    rectangle(corridor->triangles, -50, 50, -4, 4, 0);
    auto bridge = std::make_shared<RenderMesh>(*corridor);
    rectangle(bridge->triangles, -35, 25, 0, 18, 10);
    Worker worker;
    auto wait_for = [&](const std::shared_ptr<RenderMesh> &mesh, Viewport viewport, std::uint64_t stamp) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        do {
            if (auto value = worker.submit(mesh, {}, stamp, viewport, {})) {
                check(value->floor && !value->floor->fill.empty(), "worker lost the active deck");
                check(value->column && value->column->crossings.size() == (mesh == bridge ? 2u : 1u),
                      "worker returned stale floor colours after changing scene");
                return value->shot;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        throw std::runtime_error("asynchronous camera produced no matching shot");
    };
    auto first = wait_for(corridor, panel, 1000);
    Viewport small{180, 105, 1.3f};
    check(!worker.submit(corridor, {}, 1000, small, {}), "resize returned a shot for the old viewport");
    check(wait_for(corridor, small, 1000).zoom < first.zoom, "worker did not refit on resize");
    check(!worker.submit(bridge, {}, 1010, panel, {}), "a completed shot leaked across scene changes");
    auto second = wait_for(bridge, panel, 1010);
    Terrain terrain(bridge->triangles);
    check(terrain.visible({}, iso_basis(orientation(second)).forward), "worker selected an occluded shot");
    worker.reset();
    auto resumed = wait_for(corridor, small, 1500);
    check(resumed.zoom < first.zoom, "resuming camera used the previous session or viewport");
}
} // namespace
int wmain(int argc, wchar_t **argv) {
    try {
        collision_bounds();
        geometry_and_framing();
        connection_framing();
        stacked_framing();
        vertical_preference();
        floor_highlight();
        jumping();
        vertical_travel();
        landing_continuity();
        motion_limits();
        game_relative_view();
        complexity_zoom();
        temporary_inspection();
        worker_lifecycle();
        std::cout << "PASS junctions, occlusion, vertical preference, speed/zoom, stationary hold, resize, "
                     "two landings, "
                     "midair steering, ramp, teleport, shallow pitch, screen-relative turns, "
                     "manual inspection, walk/drop resume, smoothing and worker lifecycle\n";
        if (argc == 4 && std::wstring_view(argv[1]) == L"--replay")
            replay(argv[2], endfield_map::assets::utf8(argv[3]));
        else if (argc != 1)
            throw std::runtime_error("Usage: map_auto_camera_tests [--replay <game root> <scene id>]");
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
