#include "presentation/software.hpp"
#include "presentation/state.hpp"
#include "presentation/dynamic_mesh.hpp"
#include "presentation/view.hpp"
#include "auto_camera/terrain.hpp"
#include <iostream>
#include <chrono>
#include <fstream>
#include <numbers>
#include <optional>
#include <sstream>

using namespace endfield_map;

namespace {
bool motion = false;
bool stacked = false;
std::uint64_t device_id = 0;
float vertical_speed = 0;
std::optional<float> fixed_facing;
float fixed_yaw = 0;
assets::Point motion_origin{};
assets::Json navigation_request;
assets::Json dynamic_snapshot;
bool navigation_progress_only = false;
bool navigation_follow = false;
unsigned follow_frames = 0;
std::uint64_t follow_queries = 0;
std::optional<SampleState> follow_base;
assets::Point follow_anchor{};
float follow_original_distance = 0;
struct RecordedPoint {
    unsigned frame;
    assets::Point position;
};
std::vector<RecordedPoint> recording;
void read_recording(const std::filesystem::path &file) {
    std::ifstream input(file);
    std::string line;
    assets::require(std::getline(input, line) && line == "frame,x,y,z", "Expected 60 Hz frame,x,y,z CSV");
    while (std::getline(input, line)) {
        std::replace(line.begin(), line.end(), ',', ' ');
        std::istringstream row(line);
        RecordedPoint r{};
        auto &p = r.position;
        assets::require((row >> r.frame >> p.x >> p.y >> p.z) && (row >> std::ws).eof() &&
                            std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
                            (recording.empty() || r.frame > recording.back().frame),
                        "Invalid or unordered recording");
        recording.push_back(r);
    }
    assets::require(!recording.empty(), "Empty recording");
}
void sample(unsigned frame) {
    auto s = presentation::state().read_sample();
    if (!recording.empty()) {
        const auto &r = recording[std::min<size_t>(frame, recording.size() - 1)];
        s.game_time = r.frame / 60.;
        s.x = r.position.x;
        s.y = r.position.y;
        s.z = r.position.z;
        Sleep(12);
    }
    if (stacked || device_id || !navigation_request.is_null() || !dynamic_snapshot.is_null())
        Sleep(8);
    if (navigation_follow) {
        auto &state = presentation::state();
        if (!follow_base) {
            auto route = state.diagnostic_route.load();
            if (route && route->status == navigation::Status::ready && !route->updating) {
                assets::require(route->segments.size() > 4, "Follow fixture needs a nontrivial route");
                follow_base = s;
                follow_original_distance = route->distance;
                auto index = route->segments.size() / 4;
                while (index + 1 < route->segments.size() &&
                       route->segments[index].action != navigation::Action::walk)
                    ++index;
                const auto &segment = route->segments[index];
                follow_anchor = presentation::mul(presentation::add(segment.a, segment.b), .5f);
                follow_anchor.y += .1f;
                auto channel = state.navigation_progress.load();
                auto progress = channel ? channel->latest.load() : nullptr;
                assets::require(bool(progress), "Follow fixture needs query diagnostics");
                follow_queries = progress->queries;
            }
        }
        if (follow_base) {
            s = *follow_base;
            ++follow_frames;
            if (follow_frames <= 30) {
                s.valid = 0;
                s.target = {};
            } else if (follow_frames <= 60)
                s.main_hud = 0;
            else {
                s.main_hud = 1;
                s.x = follow_anchor.x;
                s.y = follow_anchor.y;
                s.z = follow_anchor.z;
            }
        }
    }
    if (vertical_speed) {
        // Pace this diagnostic so the background planner sees elapsed time
        // and the render thread can settle before the midpoint capture.
        static ULONGLONG start = 0;
        if (!frame) {
            start = GetTickCount64();
            motion_origin.y = s.y;
        }
        Sleep(12);
        s.y = motion_origin.y + vertical_speed * float(GetTickCount64() - start) / 1000.f;
    }
    if (motion) {
        if (!frame)
            motion_origin = {s.x, s.y, s.z};
        s.x = motion_origin.x + std::sin(float(frame) * .017f) * 12;
        s.z = motion_origin.z + std::cos(float(frame) * .017f) * 12;
        float angle = float(frame) * .011f;
        s.facing = HorizontalDirection::from(std::sin(angle), std::cos(angle));
        float c = std::cos(angle * .6f), t = std::sin(angle * .6f);
        s.camera = {{c, 0, t}, {-.5f * t, .8660254f, .5f * c}};
    } else if (fixed_facing) {
        float angle = *fixed_facing * std::numbers::pi_v<float> / 180;
        s.facing = HorizontalDirection::from(std::sin(angle), std::cos(angle));
        float yaw = fixed_yaw * std::numbers::pi_v<float> / 180;
        float c = std::cos(yaw), t = std::sin(yaw);
        s.camera = {{c, 0, t}, {-.5f * t, .8660254f, .5f * c}};
    }
    s.sequence = frame;
    s.frame = frame;
    s.received_ms = GetTickCount64();
    s.camera_ms = s.received_ms;
    if (!dynamic_snapshot.is_null()) {
        auto observed = std::make_shared<mechanisms::Snapshot>(*presentation::state().mechanisms.load());
        observed->received_ms = s.received_ms;
        presentation::state().mechanisms.store(observed);
    }
    presentation::publish(s);
}
void model(const std::filesystem::path &root, unsigned repetitions, const std::string &scene_id) {
    assets::Installation installed(root);
    const auto &snapshot = dynamic_snapshot.is_null() ? navigation_request : dynamic_snapshot;
    auto scene = installed.load(scene_id, {}, false, snapshot.is_null() ? navchunks::Selection{} :
        snapshot.value("navigation_selection",navchunks::Selection{}));
    auto data = std::make_shared<presentation::SceneData>();
    data->generation = data->revision = 1;
    data->metadata = assets::scene_metadata(scene);
    data->surfaces = traversal::load_scene(win32::self_path().parent_path(), data->metadata);
    data->connections = scene.connections;
    data->mesh = assets::make_mesh(scene.geometry);
    if (!navigation_request.is_null() || !dynamic_snapshot.is_null()) {
        auto nav = std::make_shared<navigation::Scene>();
        nav->id = scene.id;
        nav->generation = nav->revision = 1;
        nav->faces = assets::navigation_faces(scene.geometry);
        nav->triangles = scene.geometry.triangles;
        nav->owners = scene.geometry.triangle_faces;
        nav->connections = scene.connections;
        nav->supports = scene.supports;
        nav->floors = scene.floor_regions;
        nav->surfaces = data->surfaces;
        data->navigation = std::move(nav);
    }
    assets::require(repetitions >= 1 && repetitions <= 10, "Invalid CPU stress repetition count");
    for (auto *vertices : {&data->mesh.triangles, &data->mesh.lines, &data->mesh.sides}) {
        auto original = *vertices;
        for (unsigned i = 1; i < repetitions; ++i)
            vertices->insert(vertices->end(), original.begin(), original.end());
    }
    for (auto &row : scene.mechanisms) {
        auto p = row.at("position").get<std::array<float, 3>>();
        data->markers.push_back({{p[0], p[1], p[2]},
                                 row.at("tier_index").is_null() ? -1 : row.at("tier_index").get<int>(),
                                 row.at("kind"),
                                 row.at("label")});
    }
    auto plan = std::make_shared<presentation::PlanData>();
    plan->generation = plan->revision = 1;
    if (scene.has_plan)
        plan->image = installed.plan(scene);
    std::cerr << "Publishing prepared model\n";
    auto &state = presentation::state();
    state.scene.store(data);
    if (scene.has_plan)
        state.plan.store(plan);
    SampleState s;
    s.valid = 1;
    s.main_hud = 1;
    s.tier = 0;
    s.tier_index = 0;
    s.generation = 1;
    s.x = 300;
    s.y = 40;
    s.z = -750;
    if (scene_id != "map01_lv003") {
        s.x = (data->mesh.low.x + data->mesh.high.x) * .5f;
        s.y = (data->mesh.low.y + data->mesh.high.y) * .5f;
        s.z = (data->mesh.low.z + data->mesh.high.z) * .5f;
    }
    if (state.diagnostic_overview) {
        assets::require(!data->connections.empty(), "No paths for the overview test");
        auto low = data->connections.front().points.front(), high = low;
        for (auto &link : data->connections) {
            for (auto p : link.points) {
                low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
                high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
            }
        }
        s.x = (low.x + high.x) * .5f;
        s.y = (low.y + high.y) * .5f;
        s.z = (low.z + high.z) * .5f;
    } else if (device_id) {
        auto found = std::find_if(data->connections.begin(), data->connections.end(),
                                  [](const auto &link) { return link.source == device_id; });
        assets::require(found != data->connections.end(), "Device not found in this scene");
        auto p = found->buttons.empty() ? found->points.front() : found->buttons.front().position;
        s.x = p.x + 2;
        s.y = p.y;
        s.z = p.z + 2;
    } else if (fixed_facing) {
        // A bounding-box centre can be in midair. Put the stationary turn on a real walkable face.
        assets::Point centre{s.x, s.y, s.z};
        float nearest = std::numeric_limits<float>::max();
        int best_layers = 0;
        const auto &points = scene.geometry.triangles;
        auto_camera::Terrain terrain(data->mesh.triangles);
        size_t stride = 3 * std::max<size_t>(1, points.size() / 6000);
        for (size_t i = 2; i < points.size(); i += stride) {
            auto p = presentation::mul(
                presentation::add(presentation::add(points[i - 2], points[i - 1]), points[i]), 1.f / 3);
            auto delta = presentation::sub(p, centre);
            float distance = presentation::dot(delta, delta);
            if (stacked) {
                int layers = 0;
                for (auto hit : terrain.floor_column(p).crossings)
                    if (std::abs(hit.y - p.y) <= 24 && std::abs(hit.y - p.y) >= 1.6f)
                        ++layers;
                if (layers < best_layers)
                    continue;
                if (layers > best_layers) {
                    best_layers = layers;
                    nearest = std::numeric_limits<float>::max();
                }
            }
            if (distance >= nearest)
                continue;
            // Prefer a representative interior junction to the edge of a large hole.
            for (assets::Point offset : {assets::Point{4, 0, 0}, {-4, 0, 0}, {0, 0, 4}, {0, 0, -4}})
                if (!terrain.below(presentation::add(p, offset), 1.5f, 1.5f))
                    distance += 2000;
            if (!terrain.adjacent_level(p))
                distance += 2000;
            if (distance < nearest) {
                nearest = distance;
                s.x = p.x;
                s.y = p.y;
                s.z = p.z;
            }
        }
        if (stacked) {
            assets::require(best_layers >= 2, "No multi-storey crossing in the sampled mesh");
            std::cerr << "Storeys within 24 m of sample: " << best_layers + 1 << "\n";
        }
    }
    strcpy_s(s.scene, scene_id.c_str());
    if (!navigation_request.is_null()) {
        auto p = navigation_request.at("player").get<std::array<float, 3>>();
        s.x = p[0];
        s.y = p[1];
        s.z = p[2];
        const auto &t = navigation_request.at("target");
        p = t.at("position").get<std::array<float, 3>>();
        s.target.status = TrackingStatus::tracked;
        s.target.x = p[0];
        s.target.y = p[1];
        s.target.z = p[2];
        s.target.custom = t.value("custom", false);
        s.target.tier = t.value("tier", -1);
        s.target.tier_index = t.value("tier_index", -1);
        strcpy_s(s.target.scene, scene_id.c_str());
        strcpy_s(s.target.key, "cpu-navigation-fixture");
        fixed_facing = 45.f;
    }
    if (!dynamic_snapshot.is_null()) {
        assets::require(dynamic_snapshot.at("scene") == scene_id, "Wrong dynamic replay scene");
        auto p = dynamic_snapshot.at("player").get<std::array<float, 3>>();
        s.x = p[0]; s.y = p[1]; s.z = p[2];
        s.tier = dynamic_snapshot.value("tier", -1);
        s.tier_index = dynamic_snapshot.value("tier_index", -1);
        mechanisms::Snapshot observed;
        observed.scene = scene_id;
        observed.generation = data->generation;
        for (const auto &row : dynamic_snapshot.at("mechanisms").at("devices")) {
            auto availability = row.at("availability").get<int>();
            assets::require(availability >= 0 && availability <= 3, "Invalid captured state");
            observed.devices.push_back({row.at("id").get<std::uint64_t>(),
                                        mechanisms::Availability(availability)});
        }
        // Replay a captured, interpreted snapshot for display only. Never
        // infer current game state or start a navigation query from this mode.
        if (!dynamic_snapshot.value("render_supports", true))
            observed.devices.clear();
        state.mechanisms.store(std::make_shared<const mechanisms::Snapshot>(observed));
        state.visual.store(presentation::compose_scene_visual(data, &observed));
        fixed_facing = 45.f;
    }
    std::cerr << "Publishing sample\n";
    state.publish(s);
    state.enabled = true;
    state.diagnostic_background = true;
}
} // namespace
int wmain(int argc, wchar_t **argv) {
    try {
        if (argc < 5 || std::wstring_view(argv[1]) != L"cpu") {
            std::cerr << "map_cpu_host cpu <game root> <output.rgba> <frames> [scale] [geometry "
                         "repetitions] [scene id] [--motion | --stacked | --overview | --device <id> | "
                         "--vertical <m/s> | --lifecycle | --traversal <csv> | --facing "
                         "<degrees>]\n";
            return 2;
        }
        auto &s = presentation::state();
        std::cerr << "Initial snapshot\n";
        s.read_sample();
        s.diagnostic_background = true;
        const bool lifecycle = argc >= 9 && std::wstring_view(argv[8]) == L"--lifecycle";
        motion = argc >= 9 && std::wstring_view(argv[8]) == L"--motion";
        stacked = argc >= 9 && std::wstring_view(argv[8]) == L"--stacked";
        if (argc >= 9 && std::wstring_view(argv[8]) == L"--traversal") {
            assets::require(argc == 10, "--traversal expects a CSV file");
            read_recording(argv[9]);
            s.diagnostic_replay = true;
            fixed_facing = 45.f;
        }
        s.diagnostic_overview = argc >= 9 && std::wstring_view(argv[8]) == L"--overview";
        if (argc >= 9 && std::wstring_view(argv[8]) == L"--dynamic-surfaces") {
            assets::require(argc == 10, "--dynamic-surfaces expects a captured diagnostic JSON");
            dynamic_snapshot = assets::Json::parse(assets::read_file(argv[9]));
        }
        if (argc >= 9 && (std::wstring_view(argv[8]) == L"--navigation" ||
                          std::wstring_view(argv[8]) == L"--navigation-progress" ||
                          std::wstring_view(argv[8]) == L"--navigation-follow")) {
            assets::require(argc == 10, "--navigation expects a request JSON");
            navigation_request = assets::Json::parse(assets::read_file(argv[9]));
            navigation_progress_only = std::wstring_view(argv[8]) == L"--navigation-progress";
            navigation_follow = std::wstring_view(argv[8]) == L"--navigation-follow";
        }
        if (s.diagnostic_overview)
            fixed_facing = 45.f;
        if (argc >= 9 && std::wstring_view(argv[8]) == L"--device") {
            assets::require(argc == 10, "--device expects a source entity id");
            device_id = std::stoull(argv[9]);
            fixed_facing = 45.f;
        }
        if (stacked)
            fixed_facing = 45.f;
        if (argc >= 9 && std::wstring_view(argv[8]) == L"--vertical") {
            assets::require(argc == 10, "--vertical expects a signed speed in m/s");
            vertical_speed = std::stof(argv[9]);
            assets::require(std::isfinite(vertical_speed) && vertical_speed != 0, "Invalid vertical speed");
            fixed_facing = 0.f;
        }
        if (argc >= 9 && std::wstring_view(argv[8]) == L"--facing") {
            assets::require(argc == 10 || (argc == 12 && std::wstring_view(argv[10]) == L"--camera-yaw"),
                            "--facing expects degrees and optional --camera-yaw degrees");
            fixed_facing = std::stof(argv[9]);
            assets::require(std::isfinite(*fixed_facing), "Non-finite facing angle");
            if (argc == 12) {
                fixed_yaw = std::stof(argv[11]);
                assets::require(std::isfinite(fixed_yaw), "Non-finite camera angle");
            }
        }
        if (argc >= 6)
            s.diagnostic_scale = std::stof(argv[5]);
        unsigned width = s.diagnostic_scale > 1 ? 1920 : 1280, height = s.diagnostic_scale > 1 ? 1200 : 720;
        std::cerr << "Loading real scene\n";
        model(argv[2], argc >= 7 ? std::stoul(argv[6]) : 1,
              argc >= 8 ? assets::utf8(argv[7]) : "map01_lv003");
        auto start = std::chrono::steady_clock::now();
        auto image = std::make_shared<assets::Image>();
        unsigned rasterized = 0;
        for (unsigned pass = 0; pass < (lifecycle ? 2u : 1u); ++pass) {
            s.enabled = true;
            presentation::Ui ui;
            presentation::Software software;
            auto frames = std::stoul(argv[4]);
            for (unsigned i = 0; i < frames; ++i) {
                sample(i);
                ++s.seen_frames;
                presentation::Frame frame;
                {
                    presentation::TimingScope total(s.cpu);
                    {
                        presentation::TimingScope layout(s.cpu_ui);
                        frame = ui.frame(width, height, {});
                    }
                    if (!frame.visible)
                        continue;
                    if (software.render(frame))
                        ++rasterized;
                    ++s.drawn_frames;
                }
                if (i == frames / 2 || image->rgba.empty()) {
                    const auto &surface = software.surface();
                    image->width = surface.width();
                    image->height = surface.height();
                    image->rgba.resize(size_t(image->width) * image->height * 4);
                    for (size_t n = 0; n < image->rgba.size(); n += 4) {
                        auto c = surface.pixels()[n / 4];
                        image->rgba[n] = std::uint8_t(c >> 16);
                        image->rgba[n + 1] = std::uint8_t(c >> 8);
                        image->rgba[n + 2] = std::uint8_t(c);
                        image->rgba[n + 3] = std::uint8_t(c >> 24);
                    }
                }
            }
        }
        auto error = s.last_error();
        if (image->rgba.empty())
            throw std::runtime_error("No CPU frame");
        assets::write_file(argv[3], image->rgba);
        assets::Json info = {
            {"scene", s.scene.load()->metadata.at("scene_id")},
            {"lifecycle", lifecycle},
            {"motion", motion},
            {"vertical_speed", vertical_speed},
            {"navigation_faces", s.scene.load()->metadata.at("faces")},
            {"connections", s.scene.load()->connections.size()},
            {"drawn_connections", {s.drawn_connections[0].load(), s.drawn_connections[1].load()}},
            {"width", image->width},
            {"height", image->height},
            {"frames", s.drawn_frames.load()},
            {"seen", s.seen_frames.load()},
            {"rasterized", rasterized},
            {"cpu_median_ms", s.cpu.percentile(.50)},
            {"cpu_p95_ms", s.cpu.percentile(.95)},
            {"cpu_ui_p95_ms", s.cpu_ui.percentile(.95)},
            {"map_ms",
             {s.map_time[0].percentile(.50), s.map_time[1].percentile(.50), s.map_time[2].percentile(.50),
              s.map_time[3].percentile(.50)}},
            {"markers", s.scene.load()->markers.size()},
            {"marker_glyphs",
             {s.marker_glyphs[0].load(), s.marker_glyphs[1].load(), s.marker_glyphs[2].load()}},
            {"marker_labels",
             {s.marker_labels[0].load(), s.marker_labels[1].load(), s.marker_labels[2].load()}},
            {"elapsed_ms",
             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count()},
            {"error", error}};
        if (s.diagnostic_replay) {
            auto path = s.diagnostic_crossing.load();
            assets::require(bool(path), "Replay did not reach the map UI");
            auto &report = info["traversal"];
            report["collision_window"] = bool(s.scene.load()->surfaces);
            report["nearby_container"] = s.diagnostic_nearby.load();
            report["suggest_previous_crossing"] = s.diagnostic_suggestion.load();
            if (auto assist = s.diagnostic_assist.load()) {
                auto a = assist->cap, b = assist->landing;
                report["candidate_cap"] = {a.x, a.y, a.z};
                report["candidate_landing"] = {b.x, b.y, b.z};
                report["air_wall_segments"] = s.scene.load()->surfaces->walls.size();
                report["check_walls"] = assist->needs_check;
                for (auto jump : {assist->first, assist->second})
                    report["jumps"].push_back(
                        {{"gait", jump.gait == traversal::Gait::sprint ? "sprint" : "run"},
                         {"distance", jump.distance},
                         {"estimated_reach", jump.reach},
                         {"air_seconds", jump.seconds}});
            }
            report["contacts"] = assets::Json::array();
            for (unsigned i = 0; i < path->count; ++i) {
                auto [p, support, ms] = path->contacts[i];
                constexpr const char *names[] = {"unknown", "unmatched", "surface", "container", "mushroom"};
                report["contacts"].push_back({{"xyz", {p.x, p.y, p.z}},
                                              {"detected_ms", ms},
                                              {"support", names[static_cast<unsigned>(support)]}});
            }
        }
        if (!navigation_request.is_null()) {
            if (auto channel = s.navigation_progress.load())
                if (auto p = channel->latest.load())
                    info["planning"] = navigation::progress_json(*p);
            auto r = s.diagnostic_route.load();
            assets::require(bool(r) || (navigation_progress_only && info.contains("planning")),
                            "No navigation result/progress reached the UI");
            if (r)
                info["route"] = {{"status", int(r->status)},
                                 {"selected", r->selected},
                                 {"candidates", r->candidates.size()},
                                 {"segments", r->segments.size()},
                                 {"drawn_segments", s.drawn_route_segments.load()},
                                 {"distance", r->distance},
                                 {"needs_check", r->needs_check},
                                 {"error", r->error}};
            if (navigation_follow) {
                assets::require(follow_frames > 90 && r && r->status == navigation::Status::ready &&
                                    !r->updating,
                                "Route did not survive actor/menu hiding and progress along corridor");
                assets::require(info.at("planning").at("queries") == follow_queries &&
                                    info.at("planning").at("follow_updates").get<std::uint64_t>() > 0,
                                "Following through hidden frames triggered unnecessary replanning");
                assets::require(r->distance < follow_original_distance && s.drawn_route_segments.load() > 0,
                                "Remaining route was not trimmed and drawn");
                info["following"] = {{"frames", follow_frames},
                                     {"initial_distance", follow_original_distance},
                                     {"queries_before", follow_queries},
                                     {"menu_and_invalid_frames", 60}};
            }
        }
        if (fixed_facing) {
            info["facing_degrees"] = *fixed_facing;
            info["camera_yaw_degrees"] = fixed_yaw;
        }
        if (auto visual = s.visual.load()) {
            info["dynamic_display"] = {{"active_supports", visual->active_supports},
                                        {"support_faces", visual->support_faces},
                                        {"triangle_vertices", visual->mesh->triangles.size()}};
            auto sample = s.read_sample();
            auto_camera::Terrain terrain(visual->mesh->triangles);
            auto floor = terrain.below({sample.x, sample.y, sample.z}, 1.5f, 1.5f);
            info["dynamic_display"]["floor_at_player"] = bool(floor);
        }
        auto path = std::filesystem::path(argv[3]);
        path += L".json";
        auto text = info.dump(2);
        assets::write_file(path,
                           assets::View(reinterpret_cast<const std::uint8_t *>(text.data()), text.size()));
        std::cout << info.dump() << '\n';
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
