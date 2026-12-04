#include "planner.hpp"
#include "win32_raii.hpp"
#include <psapi.h>
#include <chrono>
#include <fstream>
#include <iostream>
using namespace endfield_map;
assets::Json process_memory() {
    PROCESS_MEMORY_COUNTERS_EX memory{};
    if (!K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&memory),
                                 sizeof(memory)))
        return {{"error", GetLastError()}};
    return {{"private_bytes", memory.PrivateUsage},
            {"working_set_bytes", memory.WorkingSetSize},
            {"peak_working_set_bytes", memory.PeakWorkingSetSize}};
}
int wmain(int argc, wchar_t **argv) {
    try {
        assets::require(argc == 4, "map_navigation_probe <game-root> <request.json> <result.json>");
        auto request = assets::Json::parse(assets::read_file(argv[2]));
        auto initial_memory = process_memory();
        assets::Installation installed(argv[1]);
        auto loaded = installed.load(request.at("scene"));
        navigation::Scene s;
        s.id = loaded.id;
        s.faces = assets::navigation_faces(loaded.geometry);
        s.triangles = std::move(loaded.geometry.triangles);
        s.owners = std::move(loaded.geometry.triangle_faces);
        s.connections = loaded.connections;
        // Offline sensitivity control only; never changes the live Mod's input.
        if (request.value("omit_bridges_control", false))
            std::erase_if(s.connections, [](const auto &link) { return link.kind == "bridge"; });
        s.floors = loaded.floor_regions;
        auto collision_start = std::chrono::steady_clock::now();
        s.surfaces = traversal::load_window(std::filesystem::path(argv[0]).parent_path() / L"traversal.bin",
                                            assets::scene_metadata(loaded));
        double collision_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - collision_start)
                .count();
        if (s.surfaces && request.value("omit_walls_control", false)) {
            auto control = std::make_shared<traversal::Surfaces>(*s.surfaces);
            control->walls.clear();
            s.surfaces = control;
        }
        if (s.surfaces && request.value("omit_obstacles_control", false)) {
            auto control = std::make_shared<traversal::Surfaces>(*s.surfaces);
            control->obstacles.reset();
            s.surfaces = control;
        }
        auto start = std::chrono::steady_clock::now();
        navigation::Options options;
        options.target_flight_limit = request.value("target_flight_limit", size_t{4096});
        options.gpu = request.value("gpu", true);
        options.lazy_validation = request.value("lazy_validation", true);
        auto progress_path = std::filesystem::path(argv[3]);
        progress_path += L".progress.jsonl";
        std::ofstream progress_file(progress_path);
        navigation::Planner planner(s, {}, options, [&](const navigation::Progress &p) {
            progress_file << navigation::progress_json(p).dump() << '\n';
            progress_file.flush();
        });
        double build_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        auto indexed_memory = process_memory();
        auto t = request.at("target");
        TrackingTarget target;
        target.status = TrackingStatus::tracked;
        auto pos = t.at("position").get<std::array<float, 3>>();
        target.x = pos[0];
        target.y = pos[1];
        target.z = pos[2];
        target.custom = t.value("custom", false);
        target.tier = t.value("tier", -1);
        target.tier_index = t.value("tier_index", -1);
        auto key = t.value("key", std::string("probe"));
        assets::require(key.size() < sizeof(target.key) && s.id.size() < sizeof(target.scene),
                        "Target key too long");
        std::strcpy(target.key, key.c_str());
        std::strcpy(target.scene, s.id.c_str());
        auto p = request.at("player").get<std::array<float, 3>>();
        start = std::chrono::steady_clock::now();
        navigation::Route r;
        bool incomplete = false;
        const auto query_budget = request.value("query_budget_seconds", 0.f);
        planner.set_cancel([&] {
            return query_budget > 0 &&
                   std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count() >
                       query_budget;
        });
        if (!request.value("checks_only", false)) {
            try {
                r = planner.route({p[0], p[1], p[2]}, target, request.value("floor_selection", -1));
            } catch (const std::exception &e) {
                if (query_budget <= 0 ||
                    std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count() <
                        query_budget)
                    throw;
                incomplete = true;
                r.status = navigation::Status::building;
                r.error = e.what();
            }
        }
        planner.set_cancel({});
        const double query_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        const auto query_profile = planner.debug_stats();
        assets::Json cached_times = assets::Json::array();
        if (!incomplete && !request.value("checks_only", false))
            for (int repeat = 0; repeat < std::clamp(request.value("repeat", 0), 0, 5); ++repeat) {
                auto begin = std::chrono::steady_clock::now();
                auto again = planner.route({p[0], p[1], p[2]}, target, request.value("floor_selection", -1));
                assets::require(again.status == r.status, "Cached query status changed");
                cached_times.push_back(
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin)
                        .count());
            }
        auto coords = [](assets::Point v) { return assets::Json::array({v.x, v.y, v.z}); };
        assets::Json out = {{"status", int(r.status)},
                            {"endpoint", navigation::endpoint_name(r.endpoint)},
                            {"target_visible", r.target_visible},
                            {"target_search_limited", r.target_search_limited},
                            {"target_contact", coords(r.target_contact)},
                            {"final_arc", assets::Json::array()},
                            {"gpu_requested", options.gpu},
                            {"lazy_validation", options.lazy_validation},
                            {"incomplete", incomplete},
                            {"profile", query_profile},
                            {"omit_walls_control", request.value("omit_walls_control", false)},
                            {"omit_bridges_control", request.value("omit_bridges_control", false)},
                            {"static_obstacles", bool(s.surfaces && s.surfaces->obstacles)},
                            {"collision_load_ms", collision_ms},
                            {"omit_obstacles_control", request.value("omit_obstacles_control", false)},
                            {"error", r.error},
                            {"start_face", r.start_face},
                            {"goal_face", r.goal_face},
                            {"approach_face", r.approach_face},
                            {"approach", coords(r.approach)},
                            {"distance", r.distance},
                            {"needs_check", r.needs_check},
                            {"selected", r.selected},
                            {"destination", coords(r.destination)},
                            {"nodes", planner.node_count()},
                            {"edges", planner.edge_count()},
                            {"build_ms", build_ms},
                            {"query_ms", query_ms},
                            {"cached_query_ms", cached_times},
                            {"candidates", assets::Json::array()},
                            {"segments", assets::Json::array()}};
        out["process_memory"] = {
            {"initial", initial_memory}, {"indexed", indexed_memory}, {"planned", process_memory()}};
        for (auto point : r.final_arc) out["final_arc"].push_back(coords(point));
        out["transition_checks"] = assets::Json::array();
        for (const auto &check : request.value("transition_checks", assets::Json::array())) {
            auto a = check.at("a").get<std::array<float, 3>>();
            auto b = check.at("b").get<std::array<float, 3>>();
            auto result = planner.debug_drop({a[0], a[1], a[2]}, {b[0], b[1], b[2]});
            result["a"] = a;
            result["b"] = b;
            out["transition_checks"].push_back(std::move(result));
        }
        for (auto c : r.candidates)
            out["candidates"].push_back({{"position", coords(c.point)},
                                         {"tier", c.tier},
                                         {"tier_index", c.tier_index},
                                         {"matches_tier", c.matches_tier}});
        for (auto e : r.segments)
            out["segments"].push_back({{"a", coords(e.a)},
                                       {"b", coords(e.b)},
                                       {"action", navigation::action_name(e.action)},
                                       {"check", e.needs_check},
                                       {"sprint", e.sprint},
                                       {"device", e.device}});
        std::ofstream file(argv[3]);
        file << out.dump(2);
        if (request.value("debug_graph", false)) {
            auto graph_path = std::filesystem::path(argv[3]);
            graph_path += L".graph.json";
            std::ofstream graph(graph_path);
            graph << planner.debug_graph().dump();
        }
        std::cout << "nodes=" << planner.node_count() << " edges=" << planner.edge_count()
                  << " build_ms=" << build_ms << " status=" << int(r.status) << " distance=" << r.distance
                  << '\n';
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
