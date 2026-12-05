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
    std::map<std::uint64_t,assets::Json> definitions;
};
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
    for(const auto &patch : metadata.value("supports",assets::Json::array())) {
        const auto id=patch.value("id",std::uint64_t{});
        if(!id || !patch.contains("activation")) continue;
        auto [it,fresh]=plan.definitions.emplace(id,patch.at("activation"));
        if(!fresh && it->second!=patch.at("activation")) it->second={{"kind","unknown"}};
        for(const auto &p : patch["activation"].value("predicates",assets::Json::array()))
            if(auto request=support_request(p); request && seen.insert(map_var_key(*request)).second)
                plan.requests.push_back(std::move(*request));
    }
    // Observe related facts without asserting their meaning. A referenced
    // variable is not a completion predicate, nor does nonzero imply a bridge.
    // This also polls facts for streamed-out puzzle objects through the common
    // scene-variable getter; no puzzle-specific runtime calls are required.
    const auto scene = metadata.value("scene_id", "");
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
inline Availability support_availability(const assets::Json &condition,
    const std::vector<MapVarObservation> &observed,std::uint64_t now) {
    const auto kind=condition.value("kind","");
    if(kind=="always") return Availability::open;
    if(kind!="all" || !condition.value("unsupported",assets::Json::array()).empty()) return Availability::unknown;
    const auto predicates=condition.value("predicates",assets::Json::array());
    if(predicates.empty()) return Availability::unknown;
    bool unknown=false;
    for(const auto &p : predicates) {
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
    const std::vector<MapVarObservation> &observed,std::uint64_t now,const Snapshot *previous=nullptr) {
    auto next=std::make_shared<Snapshot>(base);
    for(const auto &[id,condition] : plan.definitions) {
        DeviceState state; state.id=id;
        state.availability=support_availability(condition,observed,now);
        state.evidence=condition.value("kind","")=="always"?"authored-unconditional-support":
            state.availability==Availability::unknown?"support-load-unconfirmed":"client-mapvar-support-load";
        // Namespace collisions never allow two interpretations of one entity.
        auto collision=std::find_if(next->devices.begin(),next->devices.end(),[&](auto &d){return d.id==id;});
        if(collision!=next->devices.end()) collision->availability=Availability::unknown;
        else next->devices.push_back(std::move(state));
    }
    next->revision=previous?previous->revision+!same_semantics(*previous,*next):1;
    return next;
}
} // namespace endfield_map::mechanisms
