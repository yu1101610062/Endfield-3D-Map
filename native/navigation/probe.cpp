#include "planner.hpp"
#include "effects.hpp"
#include "mechanisms/interaction_json.hpp"
#include "mechanisms/support_policy.hpp"
#include "mechanisms/effect_state.hpp"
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
        auto loaded = installed.load(request.at("scene"), {}, false,
            request.value("navigation_selection", navchunks::Selection{}));
        // Explicit offline fixture only: hold an exported graph constant while
        // comparing search implementations. Never imported by the live Mod.
        if (request.contains("replay_scene_metadata")) {
            const auto name=request.at("replay_scene_metadata").get<std::string>();
            auto metadata=assets::Json::parse(assets::read_file(
                std::filesystem::path(std::u8string(name.begin(),name.end()))));
            assets::require(metadata.at("scene_id")==loaded.id &&
                metadata.at("resource_version")==assets::scene_metadata(loaded).at("resource_version"),
                "Replay scene or resource version mismatch");
            for (auto &support : metadata.at("supports"))
                for (const char *field : {"faces","collision"}) {
                    auto &value=support.at(field);
                    if (!value.is_binary()) value=assets::Json::binary(value.at("bytes").get<assets::Bytes>());
                }
            loaded.connections=metadata.at("connections").get<std::vector<assets::Connection>>();
            loaded.supports=metadata.at("supports").get<std::vector<assets::SupportPatch>>();
            loaded.effects=metadata.at("effects").get<std::vector<assets::EffectGeometry>>();
            loaded.floor_regions=metadata.at("floor_regions");
        }
        navigation::Scene s;
        s.id = loaded.id;
        s.generation = request.value("generation", std::uint64_t{});
        s.faces = assets::navigation_faces(loaded.geometry);
        // Offline sensitivity control for investigating authored area policy.
        // This never changes the live Mod or persisted navigation data.
        const auto area_control = request.value("walkable_area_control", std::vector<unsigned>{});
        for (const auto area : area_control)
            assets::require(area > 0 && area < 32, "Invalid diagnostic navigation area");
        for (auto &face : s.faces)
            if (std::find(area_control.begin(), area_control.end(), face.area) != area_control.end())
                face.area = 0;
        s.triangles = std::move(loaded.geometry.triangles);
        s.owners = std::move(loaded.geometry.triangle_faces);
        s.connections = loaded.connections;
        auto effects=navigation::effect_connections(loaded.effects);
        s.connections.insert(s.connections.end(),effects.begin(),effects.end());
        s.supports = loaded.supports;
        std::vector<assets::Vertex> replay_collision;
        // Controlled offline experiment: resource-derived collision tops omitted
        // by the baked AI mesh. Never enabled by the runtime or saved as a route.
        if (request.contains("replay_surfaces")) {
            const auto name = request.at("replay_surfaces").get<std::string>();
            const auto input = assets::Json::parse(assets::read_file(
                std::filesystem::path(std::u8string(name.begin(),name.end()))));
            assets::require(input.is_array() && input.size() <= 250000, "Replay surface limit exceeded");
            const auto begin = s.faces.size();
            std::map<std::array<int, 6>, std::pair<int, int>> borders;
            for (const auto &triangle : input) {
                assets::NavigationFace face;
                face.count = 3;
                for (unsigned k = 0; k < 3; ++k) {
                    auto p = triangle.at(k).get<std::array<float, 3>>();
                    assets::require(std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]),
                                    "Nonfinite replay surface");
                    face.points[k] = {p[0], p[1], p[2]};
                    replay_collision.push_back({face.points[k],0});
                }
                auto a = presentation::sub(face.points[1], face.points[0]);
                auto b = presentation::sub(face.points[2], face.points[0]);
                assets::Point n{a.y*b.z-a.z*b.y, a.z*b.x-a.x*b.z, a.x*b.y-a.y*b.x};
                if (n.y <= .707107f * std::sqrt(presentation::dot(n, n))) continue;
                int id = int(s.faces.size());
                for (int k = 0; k < 3; ++k) {
                    auto keypoint = [](assets::Point p) { return std::array{
                        int(std::lround(p.x*1000)),int(std::lround(p.y*1000)),int(std::lround(p.z*1000))}; };
                    auto x = keypoint(face.points[k]), y = keypoint(face.points[(k+1)%3]);
                    if (y < x) std::swap(x,y);
                    std::array<int, 6> key{x[0],x[1],x[2],y[0],y[1],y[2]};
                    auto [it, fresh] = borders.emplace(key,std::pair{id,k});
                    if (!fresh) {
                        auto [other, side] = it->second;
                        face.neighbours[k] = other;
                        s.faces[other].neighbours[side] = id;
                    }
                }
                s.faces.push_back(face);
                s.owners.push_back(unsigned(id));
                for (unsigned k = 0; k < 3; ++k) s.triangles.push_back(face.points[k]);
            }
            std::cerr << "Replayed resource surface faces=" << s.faces.size()-begin << '\n';
        }
        // Offline sensitivity control only; never changes the live Mod's input.
        if (request.value("omit_bridges_control", false))
            std::erase_if(s.connections, [](const auto &link) { return link.kind == "bridge"; });
        s.floors = loaded.floor_regions;
        auto collision_start = std::chrono::steady_clock::now();
        s.surfaces = traversal::load_scene(std::filesystem::path(argv[0]).parent_path(),
                                            assets::scene_metadata(loaded));
        if (!replay_collision.empty() && s.surfaces && s.surfaces->obstacles) {
            auto replay = std::make_shared<traversal::Surfaces>(*s.surfaces);
            const auto &old = *replay->obstacles;
            std::vector<auto_camera::Terrain::ComputeNode> nodes;
            std::vector<auto_camera::Terrain::ComputeTriangle> triangles;
            old.terrain.append_compute(nodes,triangles);
            for (const auto &t : triangles)
                for (auto p : {t.a,t.b,t.c}) replay_collision.push_back({p,0});
            replay->obstacles = std::make_shared<traversal::Obstacles>(old.center,old.radius,old.half_height,
                auto_camera::Terrain(std::span<const assets::Vertex>{},replay_collision));
            s.surfaces = std::move(replay);
        }
        if (s.surfaces && s.surfaces->obstacles && request.contains("debug_collision_bounds")) {
            const auto box = request.at("debug_collision_bounds").get<std::array<float, 6>>();
            std::vector<auto_camera::Terrain::ComputeNode> nodes;
            std::vector<auto_camera::Terrain::ComputeTriangle> triangles;
            s.surfaces->obstacles->terrain.append_compute(nodes, triangles);
            auto clipped = assets::Json::array();
            for (const auto &t : triangles) {
                if (std::max({t.a.x,t.b.x,t.c.x}) < box[0] || std::min({t.a.x,t.b.x,t.c.x}) > box[3] ||
                    std::max({t.a.y,t.b.y,t.c.y}) < box[1] || std::min({t.a.y,t.b.y,t.c.y}) > box[4] ||
                    std::max({t.a.z,t.b.z,t.c.z}) < box[2] || std::min({t.a.z,t.b.z,t.c.z}) > box[5]) continue;
                clipped.push_back({{t.a.x,t.a.y,t.a.z},{t.b.x,t.b.y,t.b.z},{t.c.x,t.c.y,t.c.z}});
            }
            std::ofstream(std::filesystem::path(argv[3]).wstring()+L".collision.json") << clipped.dump();
        }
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
        options.allow_unconfirmed = request.value("allow_unconfirmed", true);
        options.staged_mechanism_search = request.value("staged_mechanism_search", true);
        options.mechanism_state_heuristic = request.value("mechanism_state_heuristic", true);
        options.mechanism_state_limit = request.value("mechanism_state_limit", options.mechanism_state_limit);
        options.mechanism_transition_limit = request.value("mechanism_transition_limit", options.mechanism_transition_limit);
        options.target_flight_limit = request.value("target_flight_limit", size_t{4096});
        options.gpu = request.value("gpu", true);
        options.lazy_validation = request.value("lazy_validation", true);
        options.candidate_threads = request.value("candidate_threads", size_t{8});
        auto progress_path = std::filesystem::path(argv[3]);
        progress_path += L".progress.jsonl";
        std::ofstream progress_file(progress_path);
        navigation::Planner planner(s, {}, options, [&](const navigation::Progress &p) {
            progress_file << navigation::progress_json(p).dump() << '\n';
            progress_file.flush();
        });
        // Offline replay of a captured Mod snapshot; this never reads or writes
        // the game. Explicit overrides belong in the diagnostic input file.
        assets::Json replayed_support_states=assets::Json::array();
        if (request.contains("mechanisms")) {
            const auto &m = request.at("mechanisms");
            auto snapshot = std::make_shared<mechanisms::Snapshot>();
            snapshot->scene = m.at("scene");
            snapshot->generation = m.at("generation");
            snapshot->revision = m.at("revision");
            for (const auto &entry : m.at("devices")) {
                int state = entry.at("availability"), can = entry.at("can_activate");
                assets::require(state >= 0 && state <= 3 && can >= -1 && can <= 1,
                                "Invalid replay mechanism state");
                mechanisms::DeviceState device;
                device.id = entry.at("id");
                device.availability = mechanisms::Availability(state);
                device.can_activate = mechanisms::TriState(can);
                device.permanent_unlock = entry.at("permanent");
                device.manual_puzzle=entry.value("manual_puzzle",false);
                device.manual_action=entry.value("manual_action","");
                device.evidence=entry.value("evidence","");
                device.available_stops = entry.value("available_stops", std::vector<int>{});
                snapshot->devices.push_back(std::move(device));
            }
            for (const auto &entry : m.at("controls")) {
                auto p = entry.at("position").get<std::array<float, 3>>();
                int can = entry.at("can_activate");
                assets::require(can >= -1 && can <= 1, "Invalid replay activation state");
                snapshot->controls.push_back({entry.at("id"), entry.at("target"), {p[0], p[1], p[2]},
                                              mechanisms::TriState(can), entry.at("permanent")});
                snapshot->controls.back().manual_puzzle=entry.value("manual_puzzle",false);
                if(entry.contains("interaction_regions") && entry["interaction_regions"].is_array())
                    snapshot->controls.back().regions=entry["interaction_regions"].get<std::vector<mechanisms::InteractionRegion>>();
            }
            std::vector<mechanisms::MapVarObservation> variables;
            const auto now=m.value("sample_ms",std::uint64_t{1000});
            for(const auto &entry:request.value("support_map_vars",assets::Json::array())) {
                mechanisms::MapVarObservation observation;
                if(entry.contains("request")) {
                    variables.push_back(entry.get<mechanisms::MapVarObservation>());continue;
                }
                observation.request.map_id=entry.at("map_id");
                if(entry.contains("int_key") && entry["int_key"].is_number_integer())
                    observation.request.int_key=entry["int_key"].get<std::int32_t>();
                observation.request.string_key=entry.value("string_key","");
                observation.resolved_string_key=entry.value("resolved_string_key","");
                observation.resolved_property=entry.value("resolved_property","");
                observation.resolved_map_id=entry.value("resolved_map_id","");
                observation.map_scope_source=entry.value("map_scope_source","");
                observation.sampled_ms=entry.value("sample_ms",now);
                if(entry.contains("synced") && entry["synced"].is_boolean()) observation.synced=entry["synced"].get<bool>();
                if(entry.contains("found") && entry["found"].is_boolean()) observation.found=entry["found"].get<bool>();
                if(entry.contains("value") && entry["value"].is_number_integer()) observation.value=entry["value"].get<std::int64_t>();
                variables.push_back(std::move(observation));
            }
            auto support_plan=mechanisms::support_query_plan(assets::scene_metadata(loaded));
            const auto resources=request.value("support_resources",std::vector<mechanisms::ResourceObservation>{});
            if(request.value("reinterpret_observations",false)) {
                // Explicit raw-snapshot mode runs the production policy against
                // the newly compiled capabilities. Never silently promote an old
                // partial diagnostic row into a complete runtime observation.
                auto plan=mechanisms::query_plan(assets::scene_metadata(loaded),s.generation);
                const auto all=m.at("observations").get<std::vector<mechanisms::Observation>>();
                std::vector<mechanisms::Observation> ordered;
                for(const auto &r:plan->requests) {
                    const auto found=std::find_if(all.begin(),all.end(),[&](const auto &o){return o.id==r.id;});
                    ordered.push_back(found==all.end()?mechanisms::Observation{}:*found);
                }
                auto base=mechanisms::interpret(*plan,ordered,now);
                auto supports=mechanisms::with_support_states(*base,support_plan,variables,now,nullptr,resources);
                auto accesses=mechanisms::with_access_states(*supports,*plan,all,now);
                auto transports=mechanisms::with_manual_transport_states(*accesses,*plan,all,now);
                planner.set_mechanisms(mechanisms::with_effect_states(*transports,*plan,all,variables,now));
            } else if(request.value("replay_manual_transport_observations",false)) {
                // Re-evaluate only the new manual operations while preserving
                // unrelated captured state. Partial legacy rows stay unknown.
                const auto plan=mechanisms::query_plan(assets::scene_metadata(loaded),s.generation);
                const auto all=m.at("observations").get<std::vector<mechanisms::Observation>>();
                planner.set_mechanisms(mechanisms::with_manual_transport_states(*snapshot,*plan,all,now));
            } else if (request.value("replay_exact_device_states",false)) {
                snapshot->received_ms=now;
                planner.set_mechanisms(snapshot);
            } else {
                // A captured snapshot already contains derived support states.
                // Rebuild those from the recorded variables once, rather than
                // misreading their duplicate ids as an identity collision.
                std::erase_if(snapshot->devices,[&](const auto &d) {
                    return support_plan.definitions.contains(d.id) &&
                        (d.evidence=="authored-unconditional-support" || d.evidence=="support-load-unconfirmed" ||
                         d.evidence=="client-mapvar-support-load" || d.evidence=="client-script-support-load" ||
                         d.evidence=="client-resource-control-load");
                });
                auto rebuilt=mechanisms::with_support_states(*snapshot,support_plan,variables,now,nullptr,resources);
                for(const auto &device:rebuilt->devices)
                    if(support_plan.definitions.contains(device.id))
                        replayed_support_states.push_back({{"id",device.id},{"availability",int(device.availability)},
                                                           {"evidence",device.evidence}});
                planner.set_mechanisms(std::move(rebuilt));
            }
        }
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
                            {"replayed_scene_metadata",request.value("replay_scene_metadata",std::string{})},
                            {"replayed_exact_device_states",request.value("replay_exact_device_states",false)},
                            {"staged_mechanism_search",options.staged_mechanism_search},
                            {"mechanism_state_heuristic",options.mechanism_state_heuristic},
                            {"replayed_resource_surfaces", request.contains("replay_surfaces")},
                            {"mechanism_snapshot_used", request.contains("mechanisms")},
                            {"raw_observations_reinterpreted",request.value("reinterpret_observations",false)},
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
                            {"walkable_area_control", area_control},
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
                            {"mechanisms_pending",r.mechanisms_pending},
                            {"support_extraction",loaded.support_diagnostics},
                            {"replayed_support_states",replayed_support_states},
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
                                       {"stops",e.stops},
                                       {"device", e.device},
                                       {"gates", e.gates}, {"state_pending",e.state_pending}, {"control",e.control},
                                       {"support_devices",e.support_devices}, {"manual_puzzle",e.manual_puzzle},
                                       {"manual_action",e.manual_action},{"manual_transport",e.manual_transport}});
        // Offline-only local attachment checks reuse the exact same installed
        // geometry and captured state; never synthesize an in-game marker.
        out["diagnostic_routes"]=assets::Json::array();
        const auto checks=request.value("diagnostic_routes",assets::Json::array());
        assets::require(checks.is_array() && checks.size()<=8,"Invalid diagnostic route batch");
        for(const auto &check:checks) {
            const auto destination=check.at("target").get<std::array<float,3>>();
            auto local=target;local.x=destination[0];local.y=destination[1];local.z=destination[2];
            local.custom=false;local.tier=local.tier_index=-1;
            const auto begin=std::chrono::steady_clock::now();
            const float budget=std::clamp(check.value("budget_seconds",10.f),1.f,60.f);
            planner.set_cancel([&]{return std::chrono::duration<float>(std::chrono::steady_clock::now()-begin).count()>budget;});
            assets::Json record={{"name",check.value("name","")},{"target",destination}};
            try {
                const auto result=planner.route({p[0],p[1],p[2]},local);
                record.update({{"status",int(result.status)},{"error",result.error},{"distance",result.distance},
                    {"start_face",result.start_face},{"goal_face",result.goal_face},{"needs_check",result.needs_check},
                    {"segments",assets::Json::array()}});
                for(const auto &segment:result.segments)record["segments"].push_back({{"a",coords(segment.a)},
                    {"b",coords(segment.b)},{"action",navigation::action_name(segment.action)}});
            } catch(const std::exception &e) {record["error"]=e.what();record["incomplete"]=true;}
            planner.set_cancel({});
            record["query_ms"]=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
            out["diagnostic_routes"].push_back(std::move(record));
        }
        std::ofstream file(argv[3]);
        file << out.dump(2);
        if (request.value("debug_connectivity", false)) {
            std::ofstream connectivity(std::filesystem::path(argv[3]).wstring()+L".connectivity.json");
            connectivity << planner.debug_connectivity(request.value("debug_start_face", r.start_face),
                request.value("debug_goal_face", r.goal_face)).dump();
        }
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
