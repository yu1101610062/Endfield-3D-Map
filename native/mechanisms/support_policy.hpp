#pragma once
#include "policy.hpp"
#include <tuple>
#include <set>

namespace endfield_map::mechanisms {
// A separate, deduplicated query plan avoids polling one managed getter for
// every triangle/mesh instance. Missing bindings or unsupported conditions do
// not imply a permanently loaded object.
struct SupportQueryPlan {
    std::vector<MapVarRequest> requests;
    std::vector<ResourceRequest> resources;
    std::map<std::uint64_t,assets::Json> definitions;
};
inline auto resource_key(const ResourceRequest &r) {
    return std::tuple{r.scene,r.logic_id};
}
inline std::optional<ResourceRequest> support_resource_request(const assets::Json &p) {
    const auto kind=p.value("kind","");
    if((kind!="script_control" && kind!="resource_control") || p.value("scene","").empty() ||
       !p.contains("logic_id") || !p["logic_id"].is_number_unsigned() ||
       !p["logic_id"].get<std::uint64_t>()) return {};
    return ResourceRequest{p["scene"].get<std::string>(),p["logic_id"].get<std::uint64_t>()};
}
inline auto map_var_key(const MapVarRequest &r) {
    return std::tuple{r.map_id,r.int_key,r.string_key,r.property};
}
inline std::optional<MapVarRequest> support_request(const assets::Json &p) {
    if(p.value("kind","")!="map_var" || !p.value("control_load",false) ||
       !p.contains("map_id") || !p["map_id"].is_string() || p["map_id"].get<std::string>().empty() ||
       !p.contains("key") || !p["key"].is_number_integer()) return {};
    const auto key=p["key"].get<std::int64_t>();
    if(key<0 || key>INT32_MAX) return {};
    return MapVarRequest{p["map_id"].get<std::string>(),std::int32_t(key),{}, {}};
}
inline SupportQueryPlan support_query_plan(const assets::Json &metadata) {
    SupportQueryPlan plan;
    std::set<decltype(map_var_key(MapVarRequest{}))> seen;
    std::set<decltype(resource_key(ResourceRequest{}))> resource_seen;
    const auto scene = metadata.value("scene_id", "");
    for(const auto &patch : metadata.value("supports",assets::Json::array())) {
        const auto id=patch.value("id",std::uint64_t{});
        if(!id || !patch.contains("activation")) continue;
        auto condition=patch.at("activation");
        if(condition.contains("predicates") && condition["predicates"].is_array())
            for(auto &p:condition["predicates"])
                if(p.value("kind","")=="script_control") p["scene"]=scene;
        if(condition.contains("root_control")) {
            auto &p=condition["root_control"];
            p["scene"]=scene;
            if(auto request=support_resource_request(p); request && resource_seen.insert(resource_key(*request)).second)
                plan.resources.push_back(std::move(*request));
        }
        auto [it,fresh]=plan.definitions.emplace(id,condition);
        if(!fresh && it->second!=condition) it->second={{"kind","unknown"}};
        for(const auto &p : condition.value("predicates",assets::Json::array())) {
            if(auto request=support_request(p); request && seen.insert(map_var_key(*request)).second)
                plan.requests.push_back(std::move(*request));
            if(auto request=support_resource_request(p); request && resource_seen.insert(resource_key(*request)).second)
                plan.resources.push_back(std::move(*request));
        }
    }
    // Observe related facts without asserting their meaning. A referenced
    // variable is not a completion predicate, nor does nonzero imply a bridge.
    // This also polls facts for streamed-out puzzle objects through the common
    // scene-variable getter; no puzzle-specific runtime calls are required.
    const auto graph = metadata.value("mechanism_graph", assets::Json::object());
    std::set<std::uint64_t> observed_sources;
    for(const auto &node:graph.value("nodes",assets::Json::array())) {
        const auto capabilities=node.value("capabilities",std::vector<Capability>{});
        if(std::any_of(capabilities.begin(),capabilities.end(),needs_runtime))
            observed_sources.insert(node.value("id",std::uint64_t{}));
    }
    if (!scene.empty())
        for (const auto &ref : graph.value("relations", assets::Json::array())) {
            // Full-registry discovery must not turn unrelated props into
            // thousands of recurring managed getter calls. Their references
            // remain in the graph for inspection; only bound capabilities poll.
            if (!observed_sources.contains(ref.value("source",std::uint64_t{})) ||
                ref.value("relation", "") != "map-var-reference" || !ref.contains("value") ||
                !ref["value"].is_string()) continue;
            auto key = ref["value"].get<std::string>();
            if (key.empty()) continue;
            MapVarRequest request{scene, {}, std::move(key), {}};
            if (seen.insert(map_var_key(request)).second) plan.requests.push_back(std::move(request));
        }
    if (!scene.empty())
        for (const auto &effect:metadata.value("effects",assets::Json::array())) {
            const auto c=effect.value("conditions",assets::Json::object());
            if(c.value("kind","")!="map_var" || c.value("scope","")!="current-map")continue;
            auto key=c.value("key_name","");if(key.empty())continue;
            MapVarRequest request{scene,{},std::move(key),{}};
            if(seen.insert(map_var_key(request)).second)plan.requests.push_back(std::move(request));
        }
    return plan;
}
inline Availability resource_availability(const assets::Json &predicate,
    const std::vector<ResourceObservation> &observed,std::uint64_t now) {
    const auto request=support_resource_request(predicate);
    if(!request) return Availability::unknown;
    std::optional<bool> enabled;
    for(const auto &o:observed) {
        if(resource_key(o.request)!=resource_key(*request) || !o.sampled_ms || now<o.sampled_ms ||
           now-o.sampled_ms>6000 || o.scene_valid!=true || o.scene_matches!=true ||
           o.identity_matches!=true || !o.script_enabled || !o.script_requires_default_scope) continue;
        if(*o.script_requires_default_scope &&
           predicate.value("runtime_scope","")!="default-resource-no-activity") continue;
        if(enabled && enabled!=o.script_enabled) return Availability::unknown;
        enabled=o.script_enabled;
    }
    // The runtime script decision already applies overrides to DefaultLoad.
    // Root residency alone cannot select a resource variant. Missing/streamed
    // out roots and authored defaults are never a positive or negative fact.
    return !enabled?Availability::unknown:*enabled?Availability::open:Availability::closed;
}
inline std::optional<Availability> root_control_state(const assets::Json &predicate,
    const std::vector<ResourceObservation> &observed,std::uint64_t now) {
    const auto request=support_resource_request(predicate);
    if(!request || predicate.value("runtime_scope","")!="default-resource-group") return {};
    std::optional<bool> enabled;
    bool unresolved=false;
    for(const auto &o:observed) {
        if(resource_key(o.request)!=resource_key(*request) || !o.sampled_ms || now<o.sampled_ms ||
           now-o.sampled_ms>6000 || o.scene_valid!=true || o.scene_matches!=true ||
           o.identity_matches!=true) continue;
        if(!o.control_enabled && o.scene_visible!=false) continue;
        if(o.scene_visible!=false && (o.control_requires_default_scope!=false || !o.scene_visible)) {
            unresolved=true;continue;
        }
        const bool value=o.scene_visible!=false && *o.control_enabled;
        if(enabled && *enabled!=value) return Availability::unknown;
        enabled=value;
    }
    if(unresolved) return Availability::unknown;
    if(!enabled) return {};
    return *enabled?Availability::open:Availability::closed;
}
inline Availability support_availability(const assets::Json &condition,
    const std::vector<MapVarObservation> &observed,std::uint64_t now,
    const std::vector<ResourceObservation> &resources={}) {
    // Root control delegates to the client's shared condition dispatcher. It
    // replaces our partial decoding of root behaviours, but is emitted only
    // after resource-group ownership/variants/visibility are fully resolved.
    if(condition.contains("root_control")) {
        if(const auto state=root_control_state(condition["root_control"],resources,now)) return *state;
    }
    const auto kind=condition.value("kind","");
    if(kind=="always") return Availability::open;
    if(kind!="all" || !condition.value("unsupported",assets::Json::array()).empty()) return Availability::unknown;
    const auto predicates=condition.value("predicates",assets::Json::array());
    if(predicates.empty()) return Availability::unknown;
    bool unknown=false;
    for(const auto &p : predicates) {
        if(p.value("kind","")=="script_control") {
            const auto state=resource_availability(p,resources,now);
            if(state==Availability::closed) return state;
            unknown|=state!=Availability::open;
            continue;
        }
        const auto request=support_request(p);
        if(!request || !p.contains("value") || !p["value"].is_number_integer()) {unknown=true;continue;}
        std::optional<std::int64_t> value;
        bool conflict=false;
        for(const auto &o : observed) {
            if(map_var_key(o.request)!=map_var_key(*request) || o.synced!=true || o.found!=true ||
               !o.value || !o.sampled_ms || now<o.sampled_ms || now-o.sampled_ms>6000) continue;
            if(value && value!=o.value) conflict=true;
            value=o.value;
        }
        if(!value || conflict) {unknown=true;continue;}
        const auto expected=p["value"].get<std::int64_t>();
        const auto op=p.value("compare","");
        bool passes=false;
        if(op=="eq") passes=*value==expected;
        else if(op=="ne") passes=*value!=expected;
        else if(op=="gt") passes=*value>expected;
        else if(op=="ge") passes=*value>=expected;
        else if(op=="lt") passes=*value<expected;
        else if(op=="le") passes=*value<=expected;
        else {unknown=true;continue;}
        if(!passes) return Availability::closed;
    }
    return unknown?Availability::unknown:Availability::open;
}
inline std::shared_ptr<const Snapshot> with_support_states(const Snapshot &base,const SupportQueryPlan &plan,
    const std::vector<MapVarObservation> &observed,std::uint64_t now,const Snapshot *previous=nullptr,
    const std::vector<ResourceObservation> &resources={}) {
    auto next=std::make_shared<Snapshot>(base);
    std::map<std::uint64_t,size_t> identities;
    for(size_t i=0;i<next->devices.size();++i)identities.try_emplace(next->devices[i].id,i);
    for(const auto &[id,condition] : plan.definitions) {
        DeviceState state; state.id=id;
        state.availability=support_availability(condition,observed,now,resources);
        const auto predicates=condition.value("predicates",assets::Json::array());
        const bool scripted=std::any_of(predicates.begin(),predicates.end(),[](const auto &p) {
            return p.value("kind","")=="script_control";
        });
        const bool root_controlled=condition.contains("root_control") &&
            root_control_state(condition["root_control"],resources,now).has_value();
        state.evidence=state.availability==Availability::unknown?"support-load-unconfirmed":
            root_controlled?"client-resource-control-load":
            condition.value("kind","")=="always"?"authored-unconditional-support":
            scripted?"client-script-support-load":"client-mapvar-support-load";
        // Namespace collisions never allow two interpretations of one entity.
        auto [collision,inserted]=identities.try_emplace(id,next->devices.size());
        if(!inserted) next->devices[collision->second].availability=Availability::unknown;
        else next->devices.push_back(std::move(state));
    }
    next->revision=previous?previous->revision+!same_semantics(*previous,*next):1;
    return next;
}
} // namespace endfield_map::mechanisms
