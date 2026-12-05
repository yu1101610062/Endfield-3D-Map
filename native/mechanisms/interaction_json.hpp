#pragma once
#include "interaction_types.hpp"
#include "interaction_region.hpp"
#include <nlohmann/json.hpp>

namespace endfield_map::mechanisms {
inline void to_json(nlohmann::json &j,const InteractionRegion &r) {
    j={{"identity",r.identity},{"center",r.center},{"half_size",r.half_size},{"rotation",r.rotation},
       {"radius",r.radius},{"body_offset",r.body_offset},{"sphere",r.sphere},{"polygons",r.polygons}};
}
inline void from_json(const nlohmann::json &j,InteractionRegion &r) {
    r.identity=j.at("identity");r.center=j.at("center");r.half_size=j.at("half_size");r.rotation=j.at("rotation");
    r.radius=j.at("radius");r.body_offset=j.at("body_offset");r.sphere=j.at("sphere");
    r.polygons=j.value("polygons",std::vector<std::vector<InteractionVector>>{});
    bool valid=std::isfinite(r.radius) && std::isfinite(r.body_offset) && std::abs(r.body_offset)<=4;
    for(auto v:r.center)valid&=std::isfinite(v);
    float norm=0;for(auto v:r.rotation){valid&=std::isfinite(v);norm+=v*v;}
    valid&=std::abs(norm-1)<.002f;
    if(r.sphere)valid&=r.radius>0 && r.radius<=100;
    else for(auto v:r.half_size)valid&=std::isfinite(v) && v>0 && v<=100;
    valid&=r.polygons.size()<=128 && (!r.sphere || r.polygons.empty());
    for(const auto &p:r.polygons) {
        valid&=p.size()>=3 && p.size()<=512;
        for(const auto &v:p)for(auto x:v)valid&=std::isfinite(x);
    }
    if(!valid)throw std::runtime_error("Invalid interaction region");
}
inline void to_json(nlohmann::json &j, const InteractionSiteCandidate &c) {
    j = {{"identity", c.identity}, {"source", c.source}, {"component_type", c.component_type},
        {"observer_type", c.observer_type}, {"provenance", c.provenance}, {"evidence", c.evidence},
        {"error", c.error}, {"shape", c.shape}, {"operation_kind", c.operation_kind}, {"sample_ms", c.sampled_ms},
        {"requested_operation_component",c.requested_operation_component}, {"operation_component_type",c.operation_component_type},
        {"action_method", c.action_method}, {"action_owner", c.action_owner}, {"action_bound_to_core", c.action_bound_to_core},
        {"bound_to_trigger", c.bound_to_trigger}, {"geometry_verified", c.geometry_verified},
        {"usable_for_approach", c.usable_for_approach}, {"tested_player_point", c.tested_player_point},
        {"world_polygons",c.world_polygons}};
#define INTERACTION_OPTIONAL(name) j[#name] = c.name ? nlohmann::json(*c.name) : nlohmann::json()
    INTERACTION_OPTIONAL(trigger_id); INTERACTION_OPTIONAL(shape_value);
    INTERACTION_OPTIONAL(action_trigger_id); INTERACTION_OPTIONAL(region_trigger_id);
    INTERACTION_OPTIONAL(option_key);
    INTERACTION_OPTIONAL(component_uid); INTERACTION_OPTIONAL(observer_uid);
    INTERACTION_OPTIONAL(operation_component_uid);
    INTERACTION_OPTIONAL(local_anchor); INTERACTION_OPTIONAL(local_size);
    INTERACTION_OPTIONAL(local_check_offset); INTERACTION_OPTIONAL(local_radius);
    INTERACTION_OPTIONAL(world_anchor); INTERACTION_OPTIONAL(world_size); INTERACTION_OPTIONAL(world_radii);
    INTERACTION_OPTIONAL(world_radius); INTERACTION_OPTIONAL(world_rotation);
    INTERACTION_OPTIONAL(world_bounds_min); INTERACTION_OPTIONAL(world_bounds_max);
    INTERACTION_OPTIONAL(trigger_enabled); INTERACTION_OPTIONAL(component_enabled);
    INTERACTION_OPTIONAL(initialized); INTERACTION_OPTIONAL(started); INTERACTION_OPTIONAL(released);
    INTERACTION_OPTIONAL(interactive_direction_check); INTERACTION_OPTIONAL(player_direction_check);
    INTERACTION_OPTIONAL(check_radius); INTERACTION_OPTIONAL(check_height);
    INTERACTION_OPTIONAL(check_angle); INTERACTION_OPTIONAL(check_angle_offset);
    INTERACTION_OPTIONAL(line_of_sight_required); INTERACTION_OPTIONAL(leader_in_trigger_now);
    INTERACTION_OPTIONAL(raw_leader_in_trigger_now); INTERACTION_OPTIONAL(condition_succeeded);
    INTERACTION_OPTIONAL(check_succeeded_now); INTERACTION_OPTIONAL(locked);
    INTERACTION_OPTIONAL(has_logic_cooldown); INTERACTION_OPTIONAL(condition_failed);
#undef INTERACTION_OPTIONAL
}
inline nlohmann::json interaction_json(const InteractionSiteObservation &o) {
    auto optional = [](const auto &v) { return v ? nlohmann::json(*v) : nlohmann::json(); };
    return {{"schema", 1}, {"entity_id", o.entity_id}, {"sample_ms", o.sampled_ms},
        {"source", o.source}, {"error", o.error}, {"evidence", o.evidence},
        {"entity_loaded", optional(o.entity_loaded)}, {"trigger_collection_found", optional(o.trigger_collection_found)},
        {"trigger_component_count", optional(o.trigger_component_count)}, {"truncated", o.truncated},
        {"candidates", o.candidates}, {"player_gameplay_position", optional(o.player_gameplay_position)},
        {"player_sample_world", optional(o.player_sample_world)}, {"player_center_offset", optional(o.player_center_offset)},
        {"nav_origin_verified", o.nav_origin_verified}, {"player_body_offset", optional(o.player_body_offset)},
        {"player_sample_radius", optional(o.player_sample_radius)},
        {"player_sample_is_main_character", optional(o.player_sample_is_main_character)},
        {"player_sample_source", o.player_sample_source}};
}
} // namespace endfield_map::mechanisms
