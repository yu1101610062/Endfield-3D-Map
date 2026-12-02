#include "camera.hpp"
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
            controller.update(terrain, p, .4 + i / 30., panel);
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
            if (auto value = worker.submit(mesh, {}, stamp, viewport, {}))
                return *value;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        throw std::runtime_error("asynchronous camera produced no matching shot");
    };
    auto first = wait_for(corridor, panel, 1000);
    check(!worker.submit(bridge, {}, 1010, panel, {}), "a completed shot leaked across scene changes");
    auto second = wait_for(bridge, panel, 1010);
    Terrain terrain(bridge->triangles);
    check(terrain.visible({}, iso_basis(orientation(second)).forward), "worker selected an occluded shot");
    worker.reset();
    Viewport small{180, 105, 1.3f};
    auto resumed = wait_for(corridor, small, 1500);
    check(resumed.zoom < first.zoom, "resuming camera used the previous session or viewport");
}
} // namespace
int wmain(int argc, wchar_t **argv) {
    try {
        geometry_and_framing();
        jumping();
        motion_limits();
        game_relative_view();
        complexity_zoom();
        temporary_inspection();
        worker_lifecycle();
        std::cout << "PASS junctions, occlusion, speed/zoom, stationary hold, resize, two landings, "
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
