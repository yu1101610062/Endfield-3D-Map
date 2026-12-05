#include "assets/scene.hpp"
#include "assets/packet.hpp"
#include "mechanisms/capability.hpp"
#include "mechanisms/support_policy.hpp"
#include "worker_protocol.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <set>

// An offline coverage audit, not a route-success test. Unknown static state is
// recorded independently of missing geometry and is never treated as disabled.
using namespace endfield_map::assets;
namespace {
constexpr std::string_view gameplay = "Data/Json/GameplayConfig/";
static_assert(packet_transport_limit==endfield_map::ipc::bulk_capacity);
void save(const std::filesystem::path &p, const Json &j) {
    auto s = j.dump(2);
    write_file(p, View(reinterpret_cast<const std::uint8_t *>(s.data()), s.size()));
}
Json read(const std::filesystem::path &p) {
    std::ifstream f(p, std::ios::binary);
    require(bool(f), "Cannot read audit input");
    // PowerShell 5 writes a UTF-8 BOM. nlohmann's stream parser accepts it.
    return Json::parse(f);
}
void add(Json &j, const std::string &key, std::uint64_t n = 1) {
    if (j.is_null()) j = Json::object();
    j[key] = j.value(key, std::uint64_t{}) + n;
}
std::string identity(const Json &j) {
    return j.is_string() ? j.get<std::string>() : j.is_null() ? "" : j.dump();
}
std::uint64_t number(const Json &j, const char *key) {
    auto it = j.find(key);
    return it != j.end() && it->is_number_unsigned() ? it->get<std::uint64_t>() :
           it != j.end() && it->is_number_integer() && it->get<std::int64_t>() >= 0 ?
               std::uint64_t(it->get<std::int64_t>()) : 0;
}
size_t length(const Json &j, const char *key) {
    auto it = j.find(key);
    return it != j.end() && (it->is_array() || it->is_object()) ? it->size() : 0;
}
bool truth(const Json &j, const char *key) {
    auto it = j.find(key);
    return it != j.end() && it->is_boolean() && it->get<bool>();
}
Json registry_inventory(Installation &installed) {
    auto levels = installed.config_json(std::string(gameplay) + "LevelBasicInfoTable.json");
    auto registry = installed.config_json(std::string(gameplay) + "WorldEntityRegistry.json");
    auto scenes = installed.scenes();
    Json out = {{"schema", 1}, {"resource_version", installed.version}, {"scenes", Json::object()},
                {"unmapped_registry_records", Json::array()}, {"registered_unlisted_scenes", Json::array()}};
    std::map<std::uint64_t, std::string> ids;
    for (const auto &[key, row] : levels.items()) {
        auto id = number(row, "idNum");
        if (id) ids[id] = row.value("id", key);
    }
    for (const auto &[id, name] : scenes.items())
        out["scenes"][id] = {{"display_name", name}, {"registered_interactives", 0},
            {"world_interactives", 0}, {"script_interactives", 0}, {"ui_classified_interactives", 0},
            {"ui_filtered_interactives", 0}, {"templates", Json::object()}};
    auto one = [&](const Json &idValue, const Json &row, bool script) {
        if (row.value("entityType", 0) != 32) return;
        const auto id = identity(idValue);
        auto it = ids.end();
        try { it = ids.find(std::stoull(id) / 100000000); } catch (const std::exception &) {}
        if (it == ids.end()) {
            out["unmapped_registry_records"].push_back({{"id", id}, {"script", script},
                                                       {"template", row.value("detailId", "")}});
            return;
        }
        auto &scene = out["scenes"][it->second];
        const auto name = row.value("detailId", "");
        add(scene, "registered_interactives");
        add(scene, script ? "script_interactives" : "world_interactives");
        add(scene, classify_template(name).is_null() ? "ui_filtered_interactives" : "ui_classified_interactives");
        add(scene["templates"], name);
    };
    const auto worldRows = registry.value("worldEntityBriefInfos", Json::object());
    for (const auto &[id, row] : worldRows.items())
        one(id, row, false);
    auto idsList = registry.value("m_scriptEntityIdList", Json::array());
    auto rows = registry.value("m_scriptEntityBriefInfo", Json::array());
    out["script_parallel_arrays_match"] = idsList.size() == rows.size();
    for (size_t i = 0; i < std::min(idsList.size(), rows.size()); ++i)
        one(idsList[i].value("scriptIdGlobal", Json()), rows[i], true);
    for (const auto &[id, row] : out["scenes"].items())
        if (!scenes.contains(id)) out["registered_unlisted_scenes"].push_back(id);
    return out;
}
Json compact(const Scene &s) {
    Json j = {{"scene_id", s.id}, {"display_name", s.name}, {"resource_version", s.version},
        {"faces", s.geometry.faces.size()}, {"triangles", s.geometry.triangles.size()/3},
        {"chunks", s.geometry.chunks}, {"has_plan", s.has_plan}, {"geometry_kind", s.geometry_kind},
        {"mechanisms", s.mechanisms}, {"interactive_inventory", s.interactives},
        {"mechanism_graph", s.mechanism_graph}, {"warnings", s.warnings},
        {"support_diagnostics", s.support_diagnostics}, {"effect_diagnostics", s.effect_diagnostics},
        {"connections", Json::array()}, {"supports", Json::array()}, {"effects", Json::array()}};
    for (const auto &c : s.connections) {
        size_t faces = 0, empty = 0;
        for (const auto &d : c.platform_decks) { faces += d.size(); empty += d.empty(); }
        Json buttons=Json::array();
        for(const auto &button:c.buttons)
            buttons.push_back({{"id",button.id},{"stop",button.stop},{"inferred",button.inferred}});
        j["connections"].push_back({{"kind", c.kind}, {"source", c.source}, {"target", c.target},
            {"buttons",std::move(buttons)},
            {"platform_motion",c.platform_motion},{"manual_operation_count",c.platform_access.size()},
            {"point_count", c.points.size()}, {"deck_face_count", c.deck.size()},
            {"platform_pose_count", c.platform_decks.size()}, {"platform_face_count", faces},
            {"empty_platform_poses", empty}, {"platform_leg_count", c.platform_legs.size()},
            {"platform_collision_triangles", c.platform_collision.size()/3},
            {"blocker_count", c.blockers.size()}, {"blocker_evidence", c.blocker_evidence}});
    }
    for (const auto &p : s.supports)
        j["supports"].push_back({{"id", p.id}, {"faces", p.faces.size()},
            {"collision_triangles", p.collision.size()/3}, {"activation", p.activation}});
    for (const auto &e : s.effects)
        j["effects"].push_back({{"id", e.id}, {"source_entity", e.source_entity},
            {"faces", e.faces.size()}, {"collision_triangles", e.collision.size()/3},
            {"transform_verified", e.transform_verified}, {"geometry_verified", e.geometry_verified},
            {"effect_binding_verified", e.effect_binding_verified},
            {"completion_verified", e.completion_verified}, {"geometry_ready_verified", e.geometry_ready_verified},
            {"unknown", e.unknown}, {"origin", e.origin}});
    return j;
}
Json runtime_queries(const Json &metadata) {
    using namespace endfield_map::mechanisms;
    const auto plan=query_plan(metadata,1);
    const auto supports=support_query_plan(metadata);
    auto cycle=[](size_t count,size_t batch){return ((count+batch-1)/batch)*50;};
    Json result={{"navigation_requests",plan->requests.size()},
        {"inspection_requests",plan->inspection_requests.size()},
        {"support_map_var_requests",supports.requests.size()},
        {"support_definitions",supports.definitions.size()},
        {"navigation_minimum_cycle_ms",cycle(plan->requests.size(),8)},
        {"inspection_minimum_cycle_ms",cycle(plan->inspection_requests.size(),4)},
        {"support_map_var_minimum_cycle_ms",cycle(supports.requests.size(),8)},
        {"observation_expiry_ms",6000},
        {"scope","Production query_plan/support_query_plan; ideal maximum batch throughput at 50ms, excludes getter cost, 3ms soft budget and frame stalls"}};
    for(const auto &request:plan->requests)
        for(const auto &cap:request.capabilities)if(needs_runtime(cap))
            add(result["navigation_capabilities"],cap.component);
    for(const auto &request:plan->inspection_requests)
        for(const auto &cap:request.capabilities)if(needs_runtime(cap))
            add(result["inspection_capabilities"],cap.component);
    for(const auto &request:supports.requests)
        add(result["map_var_key_types"],request.int_key?"integer":"string");
    return result;
}
Json payload_sizes(const Scene &s,bool exact) {
    auto meta=scene_metadata(s);
    const auto metadataBytes=Json::to_cbor(meta).size();
    size_t edges=0;
    for(const auto &face:s.geometry.faces) edges+=face.points.size();
    const auto navBytes=s.geometry.faces.size()*sizeof(NavigationFace)+
        s.geometry.triangles.size()*sizeof(Point)+s.geometry.triangle_faces.size()*sizeof(unsigned);
    // Each authored polygon edge can contribute at most two line vertices and
    // six extruded side vertices. Deduplication only reduces this upper bound.
    const auto renderUpper=(s.geometry.triangles.size()+edges*8)*sizeof(Vertex);
    const auto upper=metadataBytes+navBytes+renderUpper+4096;
    Json result={{"metadata_cbor_bytes",metadataBytes},{"navigation_binary_bytes",navBytes},
        {"render_binary_upper_bound_bytes",renderUpper},{"packet_cbor_upper_bound_bytes",upper},
        {"bulk_capacity_bytes",endfield_map::ipc::bulk_capacity},
        {"decoded_capacity_bytes",packet_decoded_limit},
        {"packet_envelope",true},
        {"metadata_raw_exceeds_transport_capacity",metadataBytes>endfield_map::ipc::bulk_capacity},
        {"raw_upper_bound_exceeds_transport_capacity",upper+packet_header_size>endfield_map::ipc::bulk_capacity},
        {"raw_upper_bound_exceeds_decoded_capacity",upper>packet_decoded_limit},
        {"transport_proven_within_capacity",upper+packet_header_size<=endfield_map::ipc::bulk_capacity},
        {"scope","raw CBOR and checked packet envelope before optional collision-cache warning; upper bound includes 4096 bytes framing margin"},
        {"runtime_queries",runtime_queries(meta)}};
    // A raw upper bound below transport capacity proves the stored fallback
    // fits. Only ambiguous large maps need an actual render mesh by default.
    const bool automaticExact=!exact && upper+packet_header_size>endfield_map::ipc::bulk_capacity;
    if(exact || automaticExact) {
        result["automatic_exact_measurement"]=automaticExact;
        meta=Json();
        // The production builder owns the mesh/navigation representation and
        // releases temporary render vectors before returning the JSON packet.
        meta=scene_packet(s);
        {
            const auto &mesh=meta.at("mesh");
            result["render_binary_exact_bytes"]=mesh.at("triangles").get_binary().size()+
                mesh.at("lines").get_binary().size()+mesh.at("sides").get_binary().size();
        }
        auto raw=Json::to_cbor(meta);
        meta=Json();
        const auto bytes=raw.size();
        const auto checksum=crc32(raw);
        result["packet_exact_cbor_bytes"]=bytes;
        result["exact_raw_exceeds_transport_capacity"]=bytes>endfield_map::ipc::bulk_capacity;
        result["exact_raw_exceeds_decoded_capacity"]=bytes>packet_decoded_limit;
        try {
            auto encoded=encode_packet(std::move(raw));
            result["packet_transport_bytes"]=encoded.size();
            result["transport_exceeds_capacity"]=encoded.size()>endfield_map::ipc::bulk_capacity;
            auto decoded=decode_packet(encoded);
            require(decoded.size()==bytes && crc32(decoded)==checksum,"Audit packet roundtrip mismatch");
            result["packet_roundtrip_verified"]=true;
            result["transport_proven_within_capacity"]=true;
        } catch(const std::exception &e) {
            result["transport_proven_within_capacity"]=false;
            result["packet_roundtrip_verified"]=false;
            result["packet_transport_error"]=e.what();
        }
    }
    return result;
}
Json analyze(const Json &s) {
    Json out = {{"schema", 1}, {"scene_id", s.value("scene_id", "")},
        {"display_name", s.value("display_name", "")}, {"resource_version", s.value("resource_version", 0u)},
        {"load_status", "loaded"}, {"warnings", s.value("warnings", Json::array())},
        {"counts", Json::object()}, {"behaviors", Json::object()}, {"components", Json::object()},
        {"node_issues", Json::object()}, {"capability_unknowns", Json::object()},
        {"templates", Json::object()}, {"nodes", Json::array()}, {"geometry_gaps", Json::array()},
        {"support_diagnostics", s.value("support_diagnostics", Json::object())},
        {"effect_diagnostics", s.value("effect_diagnostics", Json::object())},
        {"runtime_policy", "unknown is not disabled; static coverage does not establish route executability"}};
    auto &counts = out["counts"];
    out["manual_transports"]=s.value("mechanism_graph",Json::object()).value("manual_transports",Json::object());
    const bool hasNav = number(s, "faces") > 0;
    out["navigation_status"] = hasNav ? "readable_navigation" : truth(s, "has_plan") ? "plan_without_navigation" : "no_readable_navigation";
    out["geometry_kind"] = s.value("geometry_kind", "unknown");
    counts["navigation_faces"] = number(s, "faces");
    counts["navigation_triangles"] = number(s, "triangles");
    counts["ui_mechanisms"] = length(s, "mechanisms");
    counts["complete_interactive_inventory"] = length(s, "interactive_inventory");
    out["inventory_schema_present"] = s.contains("interactive_inventory");
    Json connections = s.value("connections", Json::array());
    std::set<std::string> connected, effected;
    for (const auto &c : connections) {
        connected.insert(identity(c.value("source", Json())));
        const auto kind = c.value("kind", "unknown"); add(counts, "connections");
        add(out["connection_kinds"], kind);
        Json missing = Json::array();
        const auto points = c.contains("point_count") ? number(c,"point_count") : length(c,"points");
        if (kind != "control" && points < 2) missing.push_back("path-points");
        if (kind == "bridge" && !(number(c,"deck_face_count") || length(c,"deck"))) missing.push_back("standing-surface");
        if (kind == "platform") {
            if(c.value("platform_motion","")=="callable_waypoints") {
                add(counts,"manual_platforms");
                add(counts,"manual_platform_operations",c.contains("manual_operation_count")?
                    number(c,"manual_operation_count"):length(c,"platform_access"));
            }
            if (!(number(c,"platform_face_count") || length(c,"platform_decks"))) missing.push_back("standing-surface");
            if (!(number(c,"platform_leg_count") || length(c,"platform_legs"))) missing.push_back("directed-motion-legs");
            if (!(number(c,"platform_collision_triangles") || length(c,"platform_collision"))) missing.push_back("complete-collision-body");
            if (number(c,"empty_platform_poses")) missing.push_back("one-or-more-empty-poses");
        }
        if (kind == "door" && !(number(c,"blocker_count") || length(c,"blockers"))) missing.push_back("gate-blocking-volume");
        if(kind=="lift") {
            bool inferred=false;
            for(const auto &button:c.value("buttons",Json::array())) {
                add(counts,"lift_buttons");
                if(truth(button,"inferred")) {add(counts,"lift_buttons_with_inferred_stop");inferred=true;}
            }
            if(inferred)missing.push_back("verified-button-stop-binding");
        }
        if (!missing.empty()) {
            add(counts,"connections_with_geometry_or_motion_gap");
            out["geometry_gaps"].push_back({{"source",c.value("source",Json())},{"kind",kind},{"missing",missing}});
        }
    }
    for (const auto &e : s.value("effects", Json::array())) {
        effected.insert(identity(e.value("source_entity",Json()))); add(counts,"effect_recipes");
        if (!truth(e,"geometry_verified")) add(counts,"effects_geometry_unverified");
        if (!truth(e,"effect_binding_verified")) add(counts,"effects_binding_unverified");
        if (!truth(e,"geometry_ready_verified")) add(counts,"effects_state_geometry_unverified");
        if (!truth(e,"completion_verified")) add(counts,"effects_completion_not_observed");
    }
    for (const auto &p : s.value("supports", Json::array())) {
        add(counts,"support_patches");
        const auto kind = p.value("activation",Json::object()).value("kind","unknown");
        add(out["support_activation"],kind);
        if (kind == "unknown") add(counts,"support_activation_unknown");
        else if (kind != "always") add(counts,"support_runtime_predicate_required");
    }
    auto graph = s.value("mechanism_graph",Json::object());
    out["graph_schema"]=graph.value("schema",0u);
    out["component_schema"]=graph.value("component_schema",Json::object());
    std::map<std::string, std::string> interactiveMarkers;
    for(const auto &entity:s.value("interactive_inventory",Json::array())) {
        const auto marker=identity(entity.value("id",Json()));
        if(!marker.empty() && !interactiveMarkers.emplace(marker,entity.value("template_id","")).second)
            add(counts,"duplicate_interactive_markers");
    }
    std::set<std::string> graphMarkers;
    const std::set<std::string> navBehaviors{"curve_transport","stateful_surface","launch","gate",
        "rope_transport","lift_transport","geometry_effect","motion"};
    bool capSchema = false;
    for (const auto &node : graph.value("nodes",Json::array())) {
        add(counts,"graph_nodes");
        const auto marker=identity(node.value("marker",Json()));
        if(!marker.empty() && !graphMarkers.insert(marker).second) add(counts,"duplicate_graph_markers");
        const auto id = identity(node.value("id",Json()));
        const auto tpl = node.value("template_id",""); add(out["templates"],tpl);
        const auto componentInventory=node.value("component_inventory",Json::array());
        add(counts,"component_inventory_records",componentInventory.size());
        for(const auto &component:componentInventory) {
            add(out["component_wire_types"],component.value("data_type","unknown"));
            if(component.value("component","").empty()) add(counts,"components_runtime_identity_unresolved");
        }
        if(node.contains("template_complete") && !truth(node,"template_complete"))
            add(counts,"nodes_template_schema_incomplete");
        auto caps = node.value("capabilities",Json::array());
        capSchema = capSchema || node.contains("capabilities");
        bool verified = false, potential = connected.contains(id) || effected.contains(id);
        bool unknown = false;
        for (const auto &cap : caps) {
            if (!cap.is_object()) { add(out["capability_unknowns"],"non-object-capability"); unknown=true; continue; }
            const auto behavior = cap.value("behavior","unknown"); add(out["behaviors"],behavior);
            const auto component = cap.value("component",""); if (!component.empty()) add(out["components"],component);
            bool usable = false;
            try { usable = endfield_map::mechanisms::usable_declaration(cap.get<endfield_map::mechanisms::Capability>()); }
            catch(const std::exception &) { add(out["capability_unknowns"],"invalid-capability-schema"); }
            verified = verified || usable;
            const auto runtime = cap.value("runtime","none");
            potential = potential || navBehaviors.contains(behavior) || runtime=="navigation" || runtime=="inspection";
            if(runtime=="navigation" || runtime=="inspection") add(counts,"capabilities_requiring_runtime_observation");
            if (!usable) {
                add(counts,"unverified_capabilities"); unknown=true;
                if(truth(cap,"verified")) add(counts,"unusable_verified_capability_declarations");
                if(!component.empty()) add(out["unverified_components"],component);
            }
            for (const auto &u : cap.value("unknown",Json::array())) {
                add(out["capability_unknowns"],identity(u)); unknown=true;
            }
            if (length(cap,"predicates")) add(counts,"capabilities_with_predicates");
        }
        auto issues = node.value("issues",Json::array());
        for (const auto &issue : issues) add(out["node_issues"],identity(issue));
        const bool scripted=marker.starts_with("script:") || node.contains("script_id");
        if (!truth(node,"parsed")) {
            add(counts,"nodes_instance_not_parsed");
            add(counts,scripted?"script_instance_records_missing":"world_instance_records_missing");
        } else if(scripted) add(counts,"script_instance_records_parsed");
        if(std::any_of(issues.begin(),issues.end(),[](const Json &issue) {
               const auto message=identity(issue);
               return message.starts_with("instance-read-error:") || message.starts_with("script-read-error:");
           })) add(counts,"nodes_instance_read_failed");
        if (verified) add(counts,"nodes_with_verified_behavior");
        else add(counts,"nodes_without_verified_behavior");
        if (unknown) add(counts,"nodes_with_unknown_capability");
        const bool explicitNonNav = truth(node,"non_navigation_verified") ||
            (node.contains("navigation_relevant") && node["navigation_relevant"] == false);
        std::string relevance = potential ? "navigation-evidence" : explicitNonNav ? "verified-non-navigation" : "unresolved";
        add(counts,potential ? "nodes_with_navigation_geometry_or_action_evidence" : explicitNonNav ?
            "nodes_verified_non_navigation" : "nodes_navigation_relevance_unresolved");
        if (potential && !connected.contains(id) && !effected.contains(id)) add(counts,"navigation_capabilities_without_connection_or_effect");
        out["nodes"].push_back({{"id",node.value("id",Json())},{"marker",marker},{"template_id",tpl},
            {"instance_source",scripted?"script":"world"},
            {"parsed",truth(node,"parsed")},{"relevance",relevance},{"capabilities",caps},
            {"component_inventory",componentInventory},{"issues",issues}});
    }
    out["capability_schema_present"] = capSchema;
    out["interactives_missing_graph_nodes"]=Json::array();
    if(s.contains("interactive_inventory"))
        for(const auto &[marker,tpl]:interactiveMarkers)
            if(!graphMarkers.contains(marker)) {
                add(counts,"interactives_missing_graph_nodes");
                out["interactives_missing_graph_nodes"].push_back({{"marker",marker},{"template_id",tpl}});
            }
    for (const auto &rel : graph.value("relations",Json::array())) {
        add(counts,"relations");
        if (!truth(rel,"resolved")) add(counts,"relations_not_statically_resolved");
    }
    return out;
}
Json summarize(const std::filesystem::path &dir) {
    auto expected = read(dir/L"scenes.json");
    Json inventory = std::filesystem::exists(dir/L"inventory.json") ? read(dir/L"inventory.json") : Json::object();
    Json out = {{"schema",1},{"expected_scenes",expected.size()},{"scenes",Json::array()},
        {"counts",Json::object()},{"load_status",Json::object()},{"navigation_status",Json::object()},
        {"capability_unknowns",Json::object()},{"node_issues",Json::object()},
        {"behaviors",Json::object()},{"components",Json::object()},
        {"caveat","This audits complete installed scene coverage and static extraction; it does not prove every runtime route."}};
    for (const auto &[id,name] : expected.items()) {
        const auto p=dir/L"results"/std::filesystem::path(id+".json");
        const auto run=dir/L"results"/std::filesystem::path(id+".run.json");
        Json row={{"scene_id",id},{"display_name",name},{"load_status","not-run"}};
        try {
            if (std::filesystem::exists(p)) {
                row=read(p);
                if (!row.contains("load_status")) row=analyze(row);
            } else if (std::filesystem::exists(run)) {
                auto r=read(run);
                row["load_status"]=truth(r,"timed_out") ? "timeout" : "load-failed";
                const auto log=dir/L"logs"/std::filesystem::path(id+".stderr.txt");
                std::ifstream f(log,std::ios::binary);std::string error((std::istreambuf_iterator<char>(f)),{});
                row["error"]=error;
                if(error.find("No native plan or readable scene-owned geometry")!=error.npos)
                    row["navigation_status"]="no_readable_navigation_baseline_loader_stopped_early";
            }
            if(std::filesystem::exists(run))row["process"]=read(run);
        } catch(const std::exception &e) {row["load_status"]="audit-read-failed";row["error"]=e.what();}
        auto &status=row["load_status"]; add(out["load_status"],status.get<std::string>());
        add(out["navigation_status"],row.value("navigation_status","not-observed"));
        for(auto key:{"counts","capability_unknowns","node_issues","behaviors","components",
                     "unverified_components","component_wire_types"}) {
            const auto values=row.value(key,Json::object());
            for(const auto &[k,v]:values.items())
                if(v.is_number_unsigned() || v.is_number_integer())add(out[key],k,v.get<std::uint64_t>());
        }
        if(inventory.contains("scenes") && inventory["scenes"].contains(id)) {
            auto reg=inventory["scenes"][id]; row["registry"]=reg;
            add(out["counts"],"registered_interactives",number(reg,"registered_interactives"));
            add(out["counts"],"ui_filtered_registered_interactives",number(reg,"ui_filtered_interactives"));
            if(truth(row,"inventory_schema_present")) {
                const auto raw=number(reg,"registered_interactives");
                const auto loaded=number(row.value("counts",Json::object()),"complete_interactive_inventory");
                row["registry_inventory_count_matches"]=raw==loaded;
                row["registry_minus_loaded_interactives"]=std::int64_t(raw)-std::int64_t(loaded);
                if(raw!=loaded) add(out["counts"],"scenes_with_registry_inventory_count_mismatch");
            }
        }
        const auto payload=row.value("payload",Json::object());
        if(payload.contains("runtime_queries")) {
            const auto &queries=payload.at("runtime_queries");
            for(const auto key:{"navigation_requests","inspection_requests","support_map_var_requests",
                                "navigation_minimum_cycle_ms","inspection_minimum_cycle_ms","support_map_var_minimum_cycle_ms"}) {
                const auto value=number(queries,key);
                if(!out["runtime_query_maxima"].contains(key) || value>out["runtime_query_maxima"][key].value("value",size_t{}))
                    out["runtime_query_maxima"][key]={{"value",value},{"scene_id",id}};
            }
            for(const auto key:{"navigation_minimum_cycle_ms","inspection_minimum_cycle_ms","support_map_var_minimum_cycle_ms"})
                if(number(queries,key)>6000)add(out["runtime_queues_exceeding_freshness"],key);
        }
        if(payload.contains("error"))add(out["counts"],"payload_measurement_failed");
        for(auto key:{"metadata_cbor_bytes","packet_cbor_upper_bound_bytes","packet_exact_cbor_bytes",
                      "packet_transport_bytes"}) {
            if(!payload.contains(key)) continue;
            const auto value=number(payload,key);
            if(!out["payload_maxima"].contains(key) || value>out["payload_maxima"][key].value("bytes",size_t{}))
                out["payload_maxima"][key]={{"bytes",value},{"scene_id",id}};
        }
        if(truth(payload,"metadata_exceeds_capacity"))add(out["counts"],"metadata_payload_over_capacity");
        if(truth(payload,"upper_bound_exceeds_capacity"))add(out["counts"],"packet_upper_bound_over_capacity");
        if(truth(payload,"exact_packet_exceeds_capacity"))add(out["counts"],"exact_packet_over_capacity");
        if(truth(payload,"raw_upper_bound_exceeds_decoded_capacity"))add(out["counts"],"raw_packet_upper_bound_over_decoded_capacity");
        if(truth(payload,"exact_raw_exceeds_decoded_capacity"))add(out["counts"],"exact_raw_packet_over_decoded_capacity");
        if(truth(payload,"transport_exceeds_capacity"))add(out["counts"],"packet_transport_over_capacity");
        if(payload.contains("packet_transport_error"))add(out["counts"],"packet_transport_failed");
        if(truth(payload,"packet_roundtrip_verified"))add(out["counts"],"packet_transport_roundtrips_verified");
        if(truth(payload,"transport_proven_within_capacity"))add(out["counts"],"packet_transport_within_capacity");
        const auto processBytes=number(row.value("process",Json::object()),"peak_working_set_bytes");
        if(!out.contains("process_working_set_maximum") ||
            processBytes>out["process_working_set_maximum"].value("bytes",size_t{}))
            out["process_working_set_maximum"]={{"bytes",processBytes},{"scene_id",id}};
        if(processBytes>2ull*1024*1024*1024)add(out["counts"],"scene_process_working_set_over_2gib");
        const auto commitBytes=number(row.value("process",Json::object()),"peak_pagefile_bytes");
        if(!out.contains("process_commit_maximum") ||
            commitBytes>out["process_commit_maximum"].value("bytes",size_t{}))
            out["process_commit_maximum"]={{"bytes",commitBytes},{"scene_id",id}};
        if(commitBytes>2ull*1024*1024*1024)add(out["counts"],"scene_process_commit_over_2gib");
        row.erase("nodes");row.erase("templates");row.erase("capability_unknowns");row.erase("node_issues");
        out["scenes"].push_back(std::move(row));
    }
    out["every_scene_attempted"]=!out["load_status"].contains("not-run");
    return out;
}
void self_test() {
    auto queryCapability=endfield_map::mechanisms::component_capability(
        "Beyond.Gameplay.Core.AutoMovePlatformComponent","audit-query-fixture");
    auto inspectionCapability=endfield_map::mechanisms::component_capability(
        "Beyond.Gameplay.Core.PaintingScrollComponent","audit-query-fixture");
    Json predicate={{"kind","map_var"},{"control_load",true},{"map_id","audit-map"},{"key",17}};
    const auto queries=runtime_queries({{"scene_id","audit-map"},
        {"mechanism_graph",{{"nodes",Json::array({
            {{"id",1},{"position",{0,0,0}},{"template_id","fixture"},{"capabilities",{queryCapability}}},
            {{"id",1},{"position",{0,0,0}},{"template_id","fixture"},{"capabilities",{queryCapability}}},
            {{"id",2},{"position",{0,0,0}},{"template_id","fixture"},{"capabilities",{inspectionCapability}}}})}}},
        {"supports",Json::array({
            {{"id",10},{"activation",{{"kind","all"},{"predicates",{predicate}}}}},
            {{"id",11},{"activation",{{"kind","all"},{"predicates",{predicate}}}}}})}});
    require(queries.at("navigation_requests")==1 && queries.at("inspection_requests")==1 &&
            queries.at("support_map_var_requests")==1 && queries.at("support_definitions")==2 &&
            queries.at("navigation_minimum_cycle_ms")==50,
            "Audit query counts must use production identity and map-variable deduplication");
    auto j=analyze({{"faces",0},{"has_plan",false},{"interactive_inventory",Json::array({{{"id",1}}})},
        {"mechanism_graph",{{"nodes",Json::array({{{"id",1},{"parsed",true},
            {"capabilities",Json::array({{{"behavior","curve_transport"},{"verified",false},
                {"unknown",Json::array({"schema-unknown"})}}})}}})}}},
        {"supports",Json::array({{{"activation",{{"kind","unknown"}}}}})}});
    require(j["navigation_status"]=="no_readable_navigation","Audit must retain no-nav scenes");
    require(j["counts"]["nodes_with_navigation_geometry_or_action_evidence"]==1,"Unverified movement remains potential");
    require(j["counts"]["support_activation_unknown"]==1,"Unknown activation must not mean disabled");
    require(!j["counts"].contains("nodes_verified_non_navigation"),"Unknown is not proven non-navigation");
    auto capability=endfield_map::mechanisms::component_capability(
        "Beyond.Gameplay.Core.AutoMovePlatformComponent","audit-fixture");
    auto p=analyze({{"faces",0},{"has_plan",true},
        {"connections",Json::array({{{"kind","platform"},{"source",7},{"point_count",2}}})},
        {"mechanism_graph",{{"nodes",Json::array({
            {{"id",7},{"parsed",true},{"capabilities",Json::array({Json(capability)})}},
            {{"id",8},{"parsed",true},{"non_navigation_verified",true}}
        })}}},
        {"supports",Json::array({{{"activation",{{"kind","all"}}}}})}});
    require(p["navigation_status"]=="plan_without_navigation","A map image is not a NavMesh");
    require(p["counts"]["nodes_with_verified_behavior"]==1,"Verified native behavior must be counted");
    require(p["counts"]["nodes_verified_non_navigation"]==1,"Only explicit non-navigation is conclusive");
    require(p["geometry_gaps"].size()==1 && p["geometry_gaps"][0]["missing"].size()==3,
            "Platform surface, body, and motion gaps must remain distinct");
    require(p["counts"]["support_runtime_predicate_required"]==1,
            "A decoded predicate still needs runtime observation");
    auto instances=analyze({{"mechanism_graph",{{"nodes",Json::array({
        {{"id",1},{"marker","script:10:0"},{"parsed",false}},
        {{"id",2},{"marker","script:10:1"},{"parsed",true}},
        {{"id",3},{"marker","entity:3"},{"parsed",false},
            {"issues",Json::array({"instance-read-error: invalid record"})}},
        {{"id",4},{"marker","script:10:2"},{"parsed",false},
            {"issues",Json::array({"script-read-error: invalid record"})}}
    })}}}});
    require(instances["counts"]["script_instance_records_missing"]==2 &&
                instances["counts"]["script_instance_records_parsed"]==1 &&
                instances["counts"]["world_instance_records_missing"]==1 &&
                instances["counts"]["nodes_instance_read_failed"]==2,
            "Missing static script instances must stay distinct from actual read failures");
    Scene packetFixture;
    packetFixture.config["audit_padding"]=std::string(8192,'a');
    const auto bounded=payload_sizes(packetFixture,false);
    require(truth(bounded,"transport_proven_within_capacity") && !bounded.contains("packet_transport_bytes"),
            "A bounded small packet must not require render mesh construction");
    const auto encoded=payload_sizes(packetFixture,true);
    require(truth(encoded,"packet_roundtrip_verified") && truth(encoded,"transport_proven_within_capacity") &&
                number(encoded,"packet_transport_bytes")<number(encoded,"packet_exact_cbor_bytes"),
            "Audit must validate actual compressed transport and preserve raw size separately");
    std::cout<<"capability audit distinctions passed\n";
}
} // namespace
int wmain(int argc,wchar_t **argv) {
    try {
        if(argc==2 && std::wstring_view(argv[1])==L"--self-test") {self_test();return 0;}
        if(argc==4 && std::wstring_view(argv[1])==L"--inventory") {
            Installation installed(argv[2]);save(argv[3],registry_inventory(installed));return 0;
        }
        if(argc==4 && std::wstring_view(argv[1])==L"--summarize") {save(argv[3],summarize(argv[2]));return 0;}
        if(argc==5 && (std::wstring_view(argv[1])==L"--scene" || std::wstring_view(argv[1])==L"--scene-payload")) {
            const auto started=std::chrono::steady_clock::now();
            Json result;
            try {
                Installation installed(argv[2]);
                auto scene=installed.load(utf8(argv[3]),{},true);
                result=analyze(compact(scene));
                try {result["payload"]=payload_sizes(scene,std::wstring_view(argv[1])==L"--scene-payload");}
                catch(const std::exception &e) {result["payload"]={{"error",e.what()}};}
            } catch(const std::exception &e) {
                result={{"schema",1},{"scene_id",utf8(argv[3])},{"load_status","load-failed"},{"error",e.what()}};
            }
            result["elapsed_seconds"]=std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count();
            save(argv[4],result);return 0;
        }
        std::cerr<<"map_capability_audit --inventory <game> <output.json>\n"
                    "map_capability_audit --scene <game> <scene> <output.json>\n"
                    "map_capability_audit --scene-payload <game> <scene> <output.json>\n"
                    "map_capability_audit --summarize <run-directory> <output.json>\n"
                    "map_capability_audit --self-test\n";return 2;
    }catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}
}
