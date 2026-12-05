#include "desktop.hpp"
#include "state.hpp"
#include "mechanisms/interaction_json.hpp"
#include <fstream>

namespace endfield_map::presentation {
// A local snapshot of the Mod's existing reads. Written from this maintenance
// thread, never the window thread; no additional game calls.
void write_navigation_diagnostics(DWORD game_pid) noexcept {
    static ULONGLONG next = 0;
    const auto now = GetTickCount64();
    if (now < next)
        return;
    next = now + 1000;
    try {
        auto &state = endfield_map::presentation::state();
        auto sample = state.read_sample();
        auto route = state.diagnostic_route.load();
        auto scene = state.scene.load();
        const auto &t = sample.target;
        using Json = endfield_map::assets::Json;
        Json data = {{"pid", game_pid},
                     {"heartbeat_ms", now},
                     {"build", __DATE__ " " __TIME__},
                     {"scene", sample.scene},
                     {"generation", sample.generation},
                     {"sample_ms", sample.received_ms},
                     {"valid", sample.valid},
                     {"main_hud", sample.main_hud},
                     {"player", {sample.x, sample.y, sample.z}},
                     {"tier", sample.tier},
                     {"tier_index", sample.tier_index},
                     {"target",
                      {{"status", int(t.status)},
                       {"key", t.key},
                       {"scene", t.scene},
                       {"custom", bool(t.custom)},
                       {"position", {t.x, t.y, t.z}},
                       {"tier", t.tier},
                       {"tier_index", t.tier_index},
                       {"error", t.error}}},
                     {"route", nullptr}};
        data["planning"] = nullptr;
        data["navigation_chunks"] = nullptr;
        if (auto chunks = state.navigation_chunks.load()) {
            data["navigation_chunks"] = {{"scene", chunks->scene}, {"generation", chunks->generation},
                {"observations", chunks->observations}, {"selection", chunks->selection}};
            data["navigation_selection"] = chunks->selection;
        }
        data["scene_loading"] = {{"display_ready", bool(scene)},
            {"navigation_ready", bool(scene && scene->navigation)},
            {"error", state.last_error()},
            {"timings_ms", scene ? scene->metadata.value("load_timings_ms", Json::object()) : Json::object()}};
        data["dynamic_display"] = nullptr;
        if (auto visual = state.visual.load(); visual && visual->scene == scene)
            data["dynamic_display"] = {{"active_supports", visual->active_supports},
                                       {"support_faces", visual->support_faces},
                                       {"triangle_vertices", visual->mesh->triangles.size()}};
        data["recent_queries"] = Json::array();
        if (auto channel = state.navigation_progress.load())
            if (auto history = channel->history.load())
                data["recent_queries"] = *history;
        data["mechanisms"] = nullptr;
        if (auto devices = state.mechanisms.load()) {
            Json report = {{"scene", devices->scene},       {"generation", devices->generation},
                           {"revision", devices->revision}, {"sample_ms", devices->received_ms},
                           {"devices", Json::array()},      {"controls", Json::array()}};
            if (scene && scene->metadata.contains("mechanism_graph")) {
                const auto &graph = scene->metadata["mechanism_graph"];
                report["graph"] = {{"schema", graph.value("schema", 0)},
                                   {"nodes", graph.value("nodes", Json::array()).size()},
                                   {"relations", graph.value("relations", Json::array()).size()}};
            }
            for (const auto &d : devices->devices)
                report["devices"].push_back({{"id", d.id},
                                             {"availability", int(d.availability)},
                                             {"can_activate", int(d.can_activate)},
                                             {"permanent", d.permanent_unlock},
                                             {"raw_state", d.raw_state},
                                             {"evidence", d.evidence},
                                             {"manual_puzzle", d.manual_puzzle},
                                             {"manual_action", d.manual_action},
                                             {"available_stops", d.available_stops}});
            for (const auto &c : devices->controls)
                report["controls"].push_back({{"id", c.id},
                                              {"target", c.target},
                                              {"position", {c.position.x, c.position.y, c.position.z}},
                                              {"can_activate", int(c.can_activate)},
                                              {"permanent", c.permanent_unlock},
                                              {"manual_puzzle", c.manual_puzzle},
                                              {"interaction_regions", c.regions},
                                              {"evidence", c.evidence}});
            if (auto observations = state.mechanism_observations.load()) {
                report["observations"] = Json::array();
                for (const auto &o : *observations) {
                    auto row = endfield_map::mechanisms::observation_json(o);
                    // Retain diagnostic aliases consumed by existing captures.
                    row["sample_ms"] = o.sampled_ms;
                    row["template"] = o.actual_template;
                    row["component"] = o.component_type;
                    row["locked_gameplay"] = o.root_locked_gameplay ? Json(*o.root_locked_gameplay) : Json();
                    row["locked_progress"] = o.root_locked_progress ? Json(*o.root_locked_progress) : Json();
                    report["observations"].push_back(std::move(row));
                }
            }
            data["mechanisms"] = std::move(report);
        }
        if (auto observations = state.map_var_observations.load()) {
            data["support_map_vars"] = Json::array();
            for (const auto &o : *observations) {
                auto row = Json(o);
                row["map_id"] = o.request.map_id;
                row["int_key"] = o.request.int_key ? Json(*o.request.int_key) : Json();
                row["string_key"] = o.request.string_key;
                row["sample_ms"] = o.sampled_ms;
                data["support_map_vars"].push_back(std::move(row));
            }
        }
        if (auto observations = state.resource_observations.load())
            data["support_resources"] = *observations;
        if (scene && scene->metadata.contains("support_diagnostics"))
            data["support_extraction"] = scene->metadata["support_diagnostics"];
        if (scene && scene->metadata.contains("effect_diagnostics"))
            data["effect_extraction"] = scene->metadata["effect_diagnostics"];
        if (auto channel = state.navigation_progress.load())
            if (auto p = channel->latest.load();
                p && p->generation == sample.generation && endfield_map::same_target(p->target, t))
                data["planning"] = endfield_map::navigation::progress_json(*p);
        data["static_collision"] = nullptr;
        if (scene && scene->surfaces && scene->surfaces->obstacles) {
            const auto &o = *scene->surfaces->obstacles;
            data["static_collision"] = {{"center", {o.center.x, o.center.y, o.center.z}},
                                        {"radius", o.radius},
                                        {"half_height", o.half_height},
                                        {"complete", false}};
        }
        if (route && endfield_map::same_target(route->target, t)) {
            auto &r = *route;
            data["route"] = {{"status", int(r.status)},
                             {"error", r.error},
                             {"endpoint", endfield_map::navigation::endpoint_name(r.endpoint)},
                             {"target_visible", r.target_visible},
                             {"target_search_limited", r.target_search_limited},
                             {"final_transition_started", r.final_transition_started},
                             {"target_contact", {r.target_contact.x, r.target_contact.y, r.target_contact.z}},
                             {"updating", r.updating},
                             {"support_pending", r.support_pending},
                             {"mechanisms_pending", r.mechanisms_pending},
                             {"origin", {r.origin.x, r.origin.y, r.origin.z}},
                             {"destination", {r.destination.x, r.destination.y, r.destination.z}},
                             {"selected", r.selected},
                             {"floor_selection", r.floor_selection},
                             {"start_face", r.start_face},
                             {"goal_face", r.goal_face},
                             {"approach_face", r.approach_face},
                             {"approach", {r.approach.x, r.approach.y, r.approach.z}},
                             {"distance", r.distance},
                             {"segments", r.segments.size()},
                             {"needs_check", r.needs_check},
                             {"candidates", Json::array()}};
            for (auto c : r.candidates)
                data["route"]["candidates"].push_back({{"position", {c.point.x, c.point.y, c.point.z}},
                                                       {"face", c.face},
                                                       {"tier", c.tier},
                                                       {"tier_index", c.tier_index}});
            data["route"]["first_action"] = nullptr;
            data["route"]["door_dependencies"] = Json::array();
            for (std::size_t i = 0; i < r.segments.size(); ++i)
                if (!r.segments[i].gates.empty())
                    data["route"]["door_dependencies"].push_back(
                        {{"segment", i}, {"doors", r.segments[i].gates}});
            float approach_distance = 0;
            for (const auto &e : r.segments) {
                if (e.action != endfield_map::navigation::Action::walk) {
                    data["route"]["first_action"] = {
                        {"action", endfield_map::navigation::action_name(e.action)},
                        {"a", {e.a.x, e.a.y, e.a.z}},
                        {"b", {e.b.x, e.b.y, e.b.z}},
                        {"approach_distance", approach_distance},
                        {"device", e.device},
                        {"sprint", e.sprint},
                        {"needs_check", e.needs_check},
                        {"manual_puzzle", e.manual_puzzle}};
                    break;
                }
                const auto dx = e.b.x - e.a.x, dy = e.b.y - e.a.y, dz = e.b.z - e.a.z;
                approach_distance += std::sqrt(dx * dx + dy * dy + dz * dz);
            }
        }
        auto directory = endfield_map::presentation::settings_path().parent_path();
        std::filesystem::create_directories(directory);
        auto path = directory / (L"navigation-" + std::to_wstring(game_pid) + L".json");
        auto temporary = path;
        temporary += L".tmp";
        {
            std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
            file << data.dump(2);
            file.flush();
            if (!file)
                return;
        }
        MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
    } catch (...) {
        // Diagnostics must never interrupt the overlay or retry the game reader.
    }
}

} // namespace endfield_map::presentation
