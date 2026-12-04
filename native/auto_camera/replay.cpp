#include "camera.hpp"
#include "connections.hpp"
#include <chrono>
#include <iostream>

using namespace endfield_map::auto_camera;
namespace {
struct Ledge {
    Point start, velocity, steering;
    float gravity, flight_time = 0;
    Hit landing{};
    Point at(float t) const {
        auto p = add(add(start, mul(velocity, t)), mul(steering, std::max(0.f, t - .43f)));
        p.y -= .5f * gravity * t * t;
        return p;
    }
};
// Establish the replay contact from vertical mesh samples at 120 Hz, independently of the
// camera's prediction. Vary gravity and strafe after takeoff to give it imperfect information.
void simulate_fall(Ledge &jump, const Terrain &terrain) {
    auto previous = jump.start;
    for (int i = 1; i <= 360; ++i) {
        float t = i / 120.f;
        auto p = jump.at(t);
        if (p.y < previous.y) {
            auto contact = terrain.below({p.x, previous.y, p.z}, .005f, previous.y - p.y + .005f);
            if (contact) {
                jump.landing = contact;
                jump.flight_time = t;
                return;
            }
        }
        previous = p;
    }
}
std::vector<Ledge> find_ledges(const endfield_map::assets::Geometry &geometry, const Terrain &terrain) {
    std::vector<Ledge> cases;
    for (auto &face : geometry.faces) {
        Point center{};
        for (auto p : face.points)
            center = add(center, p);
        center = mul(center, 1.f / static_cast<float>(face.points.size()));
        if (std::any_of(cases.begin(), cases.end(),
                        [&](const auto &a) { return length(sub(a.start, center)) < 30; }))
            continue;
        for (size_t i = 0; i < face.points.size(); ++i) {
            auto a = face.points[i], b = face.points[(i + 1) % face.points.size()];
            auto mid = mul(add(a, b), .5f);
            Point out{b.z - a.z, 0, a.x - b.x};
            float n = length(out);
            if (n < 2)
                continue;
            out = mul(out, (dot(out, sub(center, mid)) > 0 ? -1.f : 1.f) / n);
            auto start = terrain.below(sub(mid, mul(out, .75f)), 1.4f, 1.6f);
            if (!start || std::abs(start.point.y - mid.y) > 1.5f)
                continue;
            auto beyond = terrain.below(add(mid, mul(out, 2)), .7f, 35);
            if (!beyond || start.point.y - beyond.point.y < 5)
                continue;
            auto velocity = mul(out, 6);
            velocity.y = 2.5f;
            float strafe = (int(cases.size() % 3) - 1) * 3.f;
            Ledge jump{
                start.point, velocity, {out.z * strafe, 0, -out.x * strafe}, cases.size() % 2 ? 16.5f : 24.f};
            simulate_fall(jump, terrain);
            if (!jump.landing || start.point.y - jump.landing.point.y < 5 ||
                start.point.y - jump.landing.point.y > 29)
                continue;
            cases.push_back(jump);
            break;
        }
        if (cases.size() >= 12)
            break;
    }
    return cases;
}
void compare_layers(const endfield_map::assets::Geometry &geometry, const Terrain &terrain, Viewport view) {
    // Sample the same decks regardless of the chosen angle. Measure the
    // settled shot independently of the planner's visibility score.
    size_t count = 0, visible = 0, paths = 0, clear = 0;
    double pitch = 0;
    auto stride = std::max<size_t>(1, geometry.faces.size() / 800);
    for (size_t i = 0; i < geometry.faces.size(); i += stride) {
        const auto &points = geometry.faces[i].points;
        if (points.empty())
            continue;
        Point p{};
        for (auto v : points)
            p = add(p, v);
        auto floor = terrain.below(mul(p, 1.f / float(points.size())), .4f, .6f);
        if (!floor)
            continue;
        auto local = terrain.around(floor, 42, {});
        if (local.crowding < .45f)
            continue;
        auto shot = Planner{}.update(terrain, floor.point, 0, view);
        auto basis = endfield_map::presentation::iso_basis(orientation(shot));
        ++count;
        pitch += shot.pitch / rad;
        visible += terrain.visible(floor.point, basis.forward);
        for (auto focus : local.focus)
            if (length(sub(focus.point, floor.point)) <= 24) {
                ++paths;
                clear += terrain.visible(focus.point, basis.forward);
            }
    }
    if (count)
        std::cout << "Layered viewpoints: " << count << ", mean target pitch (deg) " << pitch / count
                  << ", feet visible " << visible << "/" << count << ", near paths visible " << clear << "/"
                  << paths << '\n';
}
void compare_walks(const endfield_map::assets::Scene &scene, const Terrain &terrain, Viewport view) {
    const auto &geometry = scene.geometry;
    using namespace endfield_map;
    struct Reading {
        float complexity, overview, inset;
    };
    std::vector<Reading> samples;
    // Distributed starts, identical 4 m/s walks, viewport and game camera. Reject paths leaving the surface.
    auto stride = std::max<size_t>(1, geometry.faces.size() / 100);
    for (size_t i = 0; i < geometry.faces.size(); i += stride) {
        const auto &face = geometry.faces[i];
        if (face.points.empty())
            continue;
        Point center{};
        for (auto p : face.points)
            center = add(center, p);
        center = mul(center, 1.f / static_cast<float>(face.points.size()));
        auto start = terrain.below(center, .4f, .6f);
        if (!start)
            continue;
        for (Point velocity : {Point{4, 0, 0}, Point{0, 0, 4}, Point{-4, 0, 0}, Point{0, 0, -4}}) {
            auto floor = start;
            std::array<Point, 46> path{};
            path[0] = start.point;
            size_t at = 1;
            for (; at < path.size(); ++at) {
                floor = terrain.below(add(path[at - 1], mul(velocity, 1.f / 15)), .45f, .45f);
                if (!floor)
                    break;
                path[at] = floor.point;
            }
            if (at != path.size())
                continue;
            Pose pose;
            Planner planner;
            for (size_t j = 0; j < at; ++j) {
                auto shot = planner.update(terrain, path[j], double(j) / 15, view, pose.seed());
                if (planner.ground())
                    fit_connections(shot, view, path[j], scene.connections);
                pose.approach(shot, 1.f / 15);
            }
            auto complexity = terrain.around(floor, 56, velocity).complexity;
            auto lens = detail_view(inset_rect({0, 0, view.width, view.height}), pose.zoom * view.density,
                                    path.back(), {{1, 0, 0}, {0, .8660254f, .5f}}, pose.detail);
            samples.push_back({complexity, pose.zoom, lens->scale / view.density});
            break;
        }
    }
    if (samples.size() < 4)
        return;
    std::sort(samples.begin(), samples.end(), [](auto a, auto b) { return a.complexity < b.complexity; });
    size_t count = samples.size() / 4;
    auto means = [&](size_t start) {
        Reading out{};
        for (size_t j = start; j < start + count; ++j) {
            out.complexity += samples[j].complexity;
            out.overview += samples[j].overview;
            out.inset += samples[j].inset;
        }
        float n = static_cast<float>(count);
        return Reading{out.complexity / n, out.overview / n, out.inset / n};
    };
    auto simple = means(0), complex = means(samples.size() - count);
    std::cout << "Equal-speed 4 m/s real-surface walks " << samples.size() << "; lowest/highest " << count
              << " complexity means " << simple.complexity << "/" << complex.complexity
              << ", displayed overview zoom " << simple.overview << "/" << complex.overview
              << ", displayed inset zoom " << simple.inset << "/" << complex.inset << '\n';
    if (complex.complexity - simple.complexity > .45f &&
        (complex.overview <= simple.overview || complex.inset < 1.2f * simple.inset))
        throw std::runtime_error("Complex real-surface walks did not focus the inset at matched speed");
}
} // namespace

void replay(const std::filesystem::path &root, const std::string &scene_id) {
    using namespace endfield_map;
    using Clock = std::chrono::steady_clock;
    assets::Installation installed(root);
    auto scene = installed.load(scene_id);
    auto mesh = assets::make_mesh(scene.geometry);
    auto begin = Clock::now();
    Terrain terrain(mesh.triangles, mesh.sides);
    auto build_ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    auto ledges = find_ledges(scene.geometry, terrain);
    if (ledges.size() < 3)
        throw std::runtime_error("The scene did not supply three separate drops");
    constexpr Viewport view{486, 307, 1.3f};
    size_t frames = 0, airborne_frames = 0, forecasts = 0, walked = 0, visible_auto = 0, visible_default = 0;
    float min_drop = 1000, max_drop = 0, min_zoom = 4, max_zoom = .5f;
    float min_pitch = 90, max_pitch = 0, worst_alignment = 1;
    double solve_ms = 0;
    double landing_turn = 0, total_turn = 0;
    size_t landing_frames = 0, visible_landing = 0;
    for (auto &ledge : ledges) {
        Planner planner;
        Pose pose;
        Inspection inspection;
        int step = 0;
        bool landed = false;
        Point heading = mul(Point{ledge.velocity.x, 0, ledge.velocity.z}, 1.f / 6);
        auto feed = [&](Point point, bool on_surface = true) {
            // Synthetic game camera pans independently of walking and reverses while standing at the landing.
            float turn = .65f * std::sin(step / 34.f) +
                         (on_surface && length(sub(point, ledge.landing.point)) < .02f ? 180 * rad : 0.f);
            auto game_right =
                HorizontalDirection::from(heading.z * std::cos(turn) - heading.x * std::sin(turn),
                                          -heading.z * std::sin(turn) - heading.x * std::cos(turn));
            auto before = pose.seed();
            auto tic = Clock::now();
            Shot shot = planner.update(terrain, point, double(step++) / 30, view, before);
            if (planner.ground())
                fit_connections(shot, view, point, scene.connections);
            solve_ms += std::chrono::duration<double, std::milli>(Clock::now() - tic).count();
            pose.approach(shot, 1.f / 30);
            // The landing phase comes from the independent trajectory, not the
            // planner's contact flag. Measure the displayed pose, not its goal.
            auto after = pose.seed();
            float turn_deg =
                std::hypot(std::remainder(after.yaw - before.yaw, 360 * rad), after.pitch - before.pitch) /
                rad;
            total_turn += turn_deg;
            if (landed)
                landing_turn += turn_deg;
            inspection.advance(point, 1.f / 30);
            auto basis = presentation::iso_basis(pose.orientation);
            CameraAxes axes{{game_right.x, 0, game_right.z},
                            {-.5f * game_right.z, .8660254f, .5f * game_right.x}};
            auto lens = detail_view(inset_rect({0, 0, view.width, view.height}), pose.zoom * view.density,
                                    point, axes, pose.detail);
            if (!lens)
                throw std::runtime_error("Missing inset during replay");
            worst_alignment =
                std::min(worst_alignment, dot(lens->basis.right, {game_right.x, 0, game_right.z}));
            min_zoom = std::min(min_zoom, pose.zoom);
            max_zoom = std::max(max_zoom, pose.zoom);
            ++frames;
            if (planner.airborne()) {
                ++airborne_frames;
                forecasts += bool(planner.forecast());
            }
            if (on_surface) {
                ++walked;
                float pitch = std::asin(std::clamp(basis.forward.y, -1.f, 1.f)) / rad;
                min_pitch = std::min(min_pitch, pitch);
                max_pitch = std::max(max_pitch, pitch);
                bool visible = terrain.visible(point, basis.forward);
                visible_auto += visible;
                if (landed) {
                    ++landing_frames;
                    visible_landing += visible;
                }
                visible_default += terrain.visible(point, presentation::iso_basis({}).forward);
            }
        };
        // Walk the available approach in both directions before leaving the ledge.
        std::vector<Point> approach{ledge.start};
        for (int i = 1; i <= 90; ++i) {
            auto p = sub(approach.back(), mul(heading, .22f));
            auto h = terrain.below(p, .55f, .55f);
            if (!h)
                break;
            approach.push_back(h.point);
        }
        for (auto p : approach)
            feed(p);
        for (auto it = approach.rbegin(); it != approach.rend(); ++it)
            feed(*it);
        auto &inspected = inspection.edit(pose.at(ledge.start), ledge.start);
        inspected.zoom = .75f;
        inspected.center = add(ledge.start, {12, 2, -6});
        for (int i = 0; i < 16; ++i)
            feed(ledge.start);
        if (!inspection.holding())
            throw std::runtime_error("Standing on a ledge cancelled inspection");
        auto offset = sub(ledge.landing.point, ledge.start);
        bool detected = false, lower_prediction = false;
        for (float t = 1.f / 30; t < ledge.flight_time; t += 1.f / 30) {
            feed(ledge.at(t), false);
            if (length(sub(ledge.at(t), ledge.start)) > .31f && inspection.holding())
                throw std::runtime_error("Leaving the ledge did not resume automatic framing");
            detected |= planner.airborne();
            lower_prediction |=
                planner.airborne() && planner.forecast() && planner.forecast().point.y < ledge.start.y - 2;
        }
        landed = true;
        for (int i = 0; i < 60; ++i)
            feed(ledge.landing.point);
        auto displayed = inspection.display(pose.at(ledge.landing.point));
        if (length(sub(displayed.center, ledge.landing.point)) > .01f ||
            std::abs(displayed.zoom - pose.zoom) > .001f)
            throw std::runtime_error("Temporary pan or zoom persisted after landing");
        if (!detected || !lower_prediction || planner.airborne() || !planner.ground() ||
            std::abs(planner.ground().point.y - ledge.landing.point.y) > .75f)
            throw std::runtime_error("Replay failed to track a ledge, descent or landing");
        min_drop = std::min(min_drop, -offset.y);
        max_drop = std::max(max_drop, -offset.y);
    }
    if (worst_alignment < .99999f)
        throw std::runtime_error("Inset disagrees with the game camera");
    std::cout << scene_id << " | nav faces " << scene.geometry.faces.size() << " | triangles "
              << mesh.triangles.size() / 3 << " | index ms " << build_ms
              << "\nSimulated drops after manual inspection on real geometry: " << ledges.size() << "/"
              << ledges.size() << " | height range " << min_drop << ".." << max_drop << " | frames " << frames
              << " | airborne with forecast " << forecasts << "/" << airborne_frames
              << "\nGround visible (displayed smoothed camera / default): " << visible_auto << "/" << walked
              << " vs " << visible_default << "/" << walked << " | displayed zoom " << min_zoom << ".."
              << max_zoom << " | summed planner elapsed ms " << solve_ms
              << "\nDisplayed pitch on surface (degrees): " << min_pitch << ".." << max_pitch
              << " | maximum game/inset side difference (degrees): "
              << std::acos(std::clamp(worst_alignment, -1.f, 1.f)) / rad << '\n';
    std::cout << "First 2 s after contact: visible " << visible_landing << "/" << landing_frames
              << ", mean angular travel per landing (deg) " << landing_turn / ledges.size()
              << ", full replay angular travel (deg/min) " << total_turn * 1800 / frames << '\n';
    compare_walks(scene, terrain, view);
    compare_layers(scene.geometry, terrain, view);
}
