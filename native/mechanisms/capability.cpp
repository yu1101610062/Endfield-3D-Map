#include "capability.hpp"
#include "reader_types.hpp"
#include "interaction_json.hpp"
#include <algorithm>
#include <array>
namespace endfield_map::mechanisms {
namespace {
struct Decoder { std::string_view component, behavior, semantic, runtime; };
// These are verified component programs, not lists of map/template names.
// State 1 means movement for AutoMove, presence for the persistent surfaces,
// and a floor number for Lifter. Preserve those distinct meanings.
constexpr std::array decoders{
    Decoder{"Beyond.Gameplay.Core.RainbowMushroomComponent", "stateful_surface", "binary_presence", "navigation"},
    Decoder{"Beyond.Gameplay.Core.InteractiveVerticalRopeComponent", "rope_transport", "binary_presence", "navigation"},
    Decoder{"Beyond.Gameplay.Core.RainbowMushroomTimeLimited", "stateful_surface", "timed_presence", "navigation"},
    Decoder{"Beyond.Gameplay.Core.InteractiveDoorCommonComponent", "gate", "binary_door", "navigation"},
    Decoder{"Beyond.Gameplay.Core.InteractCommonTwoStateComponent", "stateful_surface", "two_state_view", "none"},
    Decoder{"Beyond.Gameplay.Core.LifterCoreComponent", "lift_transport", "floor_mask", "navigation"},
    Decoder{"Beyond.Gameplay.Core.InteractiveLifterButtonComponent", "interact", "lift_call_access", "inspection"},
    Decoder{"Beyond.Gameplay.Core.ManualMovePlatformComponent", "curve_transport", "callable_waypoints", "navigation"},
    Decoder{"Beyond.Gameplay.Core.AutoMovePlatformComponent", "curve_transport", "enabled_curve_motion", "navigation"},
    Decoder{"Beyond.Gameplay.Core.InteractiveCustomCurveMoveComponent", "motion", "curve_configuration", "none"},
    Decoder{"Beyond.Gameplay.Core.InteractiveCurveMoveComponent", "motion", "curve_configuration", "none"},
    Decoder{"Beyond.Gameplay.Core.JumpMushroomComponent", "launch", "interaction_launch", "navigation"},
    Decoder{"Beyond.Gameplay.Core.JumpMachineComponent", "launch", "interaction_launch", "navigation"},
    Decoder{"Beyond.Gameplay.Core.SpringJumpMachineComponent", "launch", "interaction_launch", "navigation"},
    Decoder{"Beyond.Gameplay.Core.CommonSwitchComponent", "interact", "target_state_action", "navigation"},
    Decoder{"Beyond.Gameplay.Core.SwitchMushroomComponent", "interact", "target_state_action", "navigation"},
    Decoder{"Beyond.Gameplay.Core.InteractiveSwitchCommonNoElectricComponent", "interact", "target_state_action", "navigation"},
    Decoder{"Beyond.Gameplay.Core.PaintingScrollComponent", "geometry_effect", "model_facts_assignment", "inspection"}
};
}
std::string_view component_semantic(std::string_view component) {
    for (const auto &d : decoders) if (d.component == component) return d.semantic;
    return {};
}
Capability component_capability(std::string_view component, std::string source) {
    Capability c; c.component=component; c.source=std::move(source);
    for (const auto &d : decoders) if (d.component == component) {
        c.behavior=d.behavior; c.semantic=d.semantic; c.runtime=d.runtime;
        c.verified=true;
        c.evidence={{"authority","native-component-program"}};
        if(component=="Beyond.Gameplay.Core.RainbowMushroomComponent") c.predicates["self_control"]=true;
        if(c.semantic=="lift_call_access") {
            // _InitLifter reads its own component blackboard, not the button's
            // height. TryGetValue<int> writes zero when target_state is absent.
            // This binds lift access only; DefaultInteract delegates the action
            // to the server and is not a permanent target-state assignment.
            c.predicates={{"target_property","target"},{"floor_property","target_state"},
                          {"missing_floor",0},{"property_scope","component"}};
            c.evidence["entry_method"]="_OnClick";
            c.evidence["binding_scope"]="lift-access-only";
        }
        return c;
    }
    c.behavior="unknown"; c.unknown={"component-behaviour-unverified"};
    return c;
}
bool usable_declaration(const Capability &c) {
    if(c.schema!=1 || !c.verified || c.component.empty() || c.source.empty()) return false;
    // Operation projection consumes independently proved assignments/geometry.
    // Sampling a new operation core supplies prerequisites only, not an open
    // state. Thus a new source format can share this contract without a new
    // class-name decoder or guessed 0/1 semantics.
    if(c.behavior=="geometry_effect" && c.semantic=="model_facts_assignment" &&
       c.runtime=="inspection" && !c.effects.empty()) return true;
    for(const auto &known:decoders) if(known.component==c.component)
        return c.semantic==known.semantic && c.behavior==known.behavior &&
            (c.runtime=="none" || c.runtime=="navigation" || c.runtime=="inspection");
    return false;
}
bool needs_runtime(const Capability &c) {
    return usable_declaration(c) && (c.runtime=="navigation" || c.runtime=="inspection");
}
bool has_semantic(std::span<const Capability> capabilities, std::string_view semantic) {
    return std::any_of(capabilities.begin(),capabilities.end(),[&](const auto &c){
        return usable_declaration(c) && c.semantic==semantic;});
}
bool has_behavior(std::span<const Capability> capabilities, std::string_view behavior) {
    return std::any_of(capabilities.begin(),capabilities.end(),[&](const auto &c){
        return usable_declaration(c) && c.behavior==behavior;});
}
std::vector<std::string> interaction_entry_components(std::span<const Capability> capabilities) {
    std::vector<std::string> result;
    for(const auto &c:capabilities) {
        if(!needs_runtime(c))continue;
        if(c.behavior=="geometry_effect" || c.semantic=="target_state_action" || c.semantic=="lift_call_access" ||
           c.semantic=="interaction_launch" || c.predicates.value("self_control",false))result.push_back(c.component);
    }
    std::sort(result.begin(),result.end());
    result.erase(std::unique(result.begin(),result.end()),result.end());
    return result;
}
void to_json(nlohmann::json &j,const Capability &c) {
    j={{"schema",c.schema},{"behavior",c.behavior},{"component",c.component},{"semantic",c.semantic},
       {"source",c.source},{"runtime",c.runtime},{"verified",c.verified},{"unknown",c.unknown},
       {"predicates",c.predicates},{"effects",c.effects},{"evidence",c.evidence}};
}
void from_json(const nlohmann::json &j,Capability &c) {
    c={};
    if(!j.is_object()) { c.schema=0; return; }
    c.schema=j.value("schema",0u);c.behavior=j.value("behavior","");c.component=j.value("component","");
    c.semantic=j.value("semantic","");c.source=j.value("source","");c.runtime=j.value("runtime","none");
    c.verified=j.value("verified",false);c.unknown=j.value("unknown",std::vector<std::string>{});
    c.predicates=j.value("predicates",nlohmann::json::object());c.effects=j.value("effects",nlohmann::json::array());
    c.evidence=j.value("evidence",nlohmann::json::object());
    if(c.evidence.is_object()) for(const char *name:{"entry_method","manual_action","operation_activity"})
        if(j.contains(name) && !c.evidence.contains(name))c.evidence[name]=j.at(name);
    if(!c.predicates.is_object() || !c.effects.is_array()) {c.verified=false;c.unknown.push_back("invalid-capability-payload");}
}
nlohmann::json component_json(const ComponentObservation &o) {
    nlohmann::json j={{"component_type",o.component_type},{"requested_component",o.requested_component},
        {"component_error",o.component_error},{"component_sampled_ms",o.component_sampled_ms},
        {"door_model",o.door_model},{"door_view_state",o.door_view_state}};
#define EM_COMPONENT_FIELD(name) j[#name]=o.name?nlohmann::json(*o.name):nlohmann::json(nullptr)
    EM_COMPONENT_FIELD(component_found); EM_COMPONENT_FIELD(logic_state); EM_COMPONENT_FIELD(logic_interactable);
    EM_COMPONENT_FIELD(expanded); EM_COMPONENT_FIELD(logic_can_interact); EM_COMPONENT_FIELD(logic_pass_show_options);
    EM_COMPONENT_FIELD(can_trigger_by_button); EM_COMPONENT_FIELD(has_electric_power);
    EM_COMPONENT_FIELD(logic_initialized); EM_COMPONENT_FIELD(logic_started); EM_COMPONENT_FIELD(logic_released);
    EM_COMPONENT_FIELD(logic_hidden); EM_COMPONENT_FIELD(logic_paused); EM_COMPONENT_FIELD(logic_enabled);
    EM_COMPONENT_FIELD(lift_moving); EM_COMPONENT_FIELD(switch_once); EM_COMPONENT_FIELD(switch_requires_submission);
    EM_COMPONENT_FIELD(switch_timed); EM_COMPONENT_FIELD(door_view_settled); EM_COMPONENT_FIELD(switch_target_state);
    EM_COMPONENT_FIELD(lift_max_floor); EM_COMPONENT_FIELD(platform_current_index); EM_COMPONENT_FIELD(platform_target_index);
    EM_COMPONENT_FIELD(countdown);
#undef EM_COMPONENT_FIELD
    return j;
}
void from_json(const nlohmann::json &j,ComponentObservation &o) {
    o={}; if(!j.is_object())return;
    o.component_type=j.value("component_type","");o.requested_component=j.value("requested_component","");
    o.component_error=j.value("component_error","");o.component_sampled_ms=j.value("component_sampled_ms",std::uint64_t{});
    o.door_model=j.value("door_model","");o.door_view_state=j.value("door_view_state","");
#define EM_COMPONENT_FIELD(name) if(j.contains(#name) && !j.at(#name).is_null()) o.name=j.at(#name).get<decltype(o.name)::value_type>()
    EM_COMPONENT_FIELD(component_found); EM_COMPONENT_FIELD(logic_state); EM_COMPONENT_FIELD(logic_interactable);
    EM_COMPONENT_FIELD(expanded); EM_COMPONENT_FIELD(logic_can_interact); EM_COMPONENT_FIELD(logic_pass_show_options);
    EM_COMPONENT_FIELD(can_trigger_by_button); EM_COMPONENT_FIELD(has_electric_power);
    EM_COMPONENT_FIELD(logic_initialized); EM_COMPONENT_FIELD(logic_started); EM_COMPONENT_FIELD(logic_released);
    EM_COMPONENT_FIELD(logic_hidden); EM_COMPONENT_FIELD(logic_paused); EM_COMPONENT_FIELD(logic_enabled);
    EM_COMPONENT_FIELD(lift_moving); EM_COMPONENT_FIELD(switch_once); EM_COMPONENT_FIELD(switch_requires_submission);
    EM_COMPONENT_FIELD(switch_timed); EM_COMPONENT_FIELD(door_view_settled); EM_COMPONENT_FIELD(switch_target_state);
    EM_COMPONENT_FIELD(lift_max_floor); EM_COMPONENT_FIELD(platform_current_index); EM_COMPONENT_FIELD(platform_target_index);
    EM_COMPONENT_FIELD(countdown);
#undef EM_COMPONENT_FIELD
}
namespace {
template<class T> void read_optional(const nlohmann::json &j,const char *name,std::optional<T> &value) {
    auto it=j.find(name);value.reset();
    if(it!=j.end() && !it->is_null())value=it->get<T>();
}
template<class T> nlohmann::json optional_json(const std::optional<T> &v) {
    return v?nlohmann::json(*v):nlohmann::json(nullptr);
}
}
void to_json(nlohmann::json &j,const MapVarRequest &v) {
    j={{"map_id",v.map_id},{"int_key",optional_json(v.int_key)},{"string_key",v.string_key},{"property",v.property}};
}
void from_json(const nlohmann::json &j,MapVarRequest &v) {
    v={};v.map_id=j.value("map_id","");v.string_key=j.value("string_key","");v.property=j.value("property","");
    read_optional(j,"int_key",v.int_key);
}
void to_json(nlohmann::json &j,const MapVarObservation &v) {
    j={{"request",v.request},{"sampled_ms",v.sampled_ms},{"synced",optional_json(v.synced)},
       {"found",optional_json(v.found)},{"value",optional_json(v.value)},{"resolved_string_key",v.resolved_string_key},
       {"resolved_property",v.resolved_property},{"source",v.source},{"error",v.error},
       {"resolved_map_id",v.resolved_map_id},{"map_scope_source",v.map_scope_source},
       {"value_signature",v.value_signature},{"method_signatures",v.method_signatures}};
}
void from_json(const nlohmann::json &j,MapVarObservation &v) {
    v={};v.request=j.value("request",MapVarRequest{});v.sampled_ms=j.value("sampled_ms",std::uint64_t{});
    read_optional(j,"synced",v.synced);read_optional(j,"found",v.found);read_optional(j,"value",v.value);
    v.resolved_string_key=j.value("resolved_string_key","");v.resolved_property=j.value("resolved_property","");
    v.source=j.value("source","");v.error=j.value("error","");v.resolved_map_id=j.value("resolved_map_id","");
    v.map_scope_source=j.value("map_scope_source","");v.value_signature=j.value("value_signature","");
    v.method_signatures=j.value("method_signatures",std::vector<std::string>{});
}
void to_json(nlohmann::json &j,const ResourceRequest &v) {
    j={{"scene",v.scene},{"logic_id",v.logic_id}};
}
void from_json(const nlohmann::json &j,ResourceRequest &v) {
    v={};v.scene=j.value("scene","");v.logic_id=j.value("logic_id",std::uint64_t{});
}
void to_json(nlohmann::json &j,const ResourceObservation &v) {
    j={{"request",v.request},{"sampled_ms",v.sampled_ms},{"resolved_entity_id",v.resolved_entity_id},
       {"scene_valid",optional_json(v.scene_valid)},{"scene_matches",optional_json(v.scene_matches)},
       {"identity_matches",optional_json(v.identity_matches)},{"loaded",optional_json(v.loaded)},
       {"control_enabled",optional_json(v.control_enabled)},
       {"control_requires_default_scope",optional_json(v.control_requires_default_scope)},
       {"scene_visible",optional_json(v.scene_visible)},{"script_registered",optional_json(v.script_registered)},
       {"script_enabled",optional_json(v.script_enabled)},
       {"script_requires_default_scope",optional_json(v.script_requires_default_scope)},
       {"logic_state",optional_json(v.logic_state)},
       {"source",v.source},{"error",v.error}};
}
void from_json(const nlohmann::json &j,ResourceObservation &v) {
    v={};v.request=j.value("request",ResourceRequest{});v.sampled_ms=j.value("sampled_ms",std::uint64_t{});
    v.resolved_entity_id=j.value("resolved_entity_id",std::uint64_t{});
    read_optional(j,"scene_valid",v.scene_valid);read_optional(j,"scene_matches",v.scene_matches);
    read_optional(j,"identity_matches",v.identity_matches);read_optional(j,"loaded",v.loaded);
    read_optional(j,"control_enabled",v.control_enabled);
    read_optional(j,"control_requires_default_scope",v.control_requires_default_scope);
    read_optional(j,"scene_visible",v.scene_visible);read_optional(j,"script_registered",v.script_registered);
    read_optional(j,"script_enabled",v.script_enabled);read_optional(j,"logic_state",v.logic_state);
    read_optional(j,"script_requires_default_scope",v.script_requires_default_scope);
    v.source=j.value("source","");v.error=j.value("error","");
}
void to_json(nlohmann::json &j,const GlobalVarObservation &v) {
    j={{"int_key",v.int_key},{"found",optional_json(v.found)},{"value",optional_json(v.value)},
       {"string_key",v.string_key},{"property",v.property},{"error",v.error}};
}
void from_json(const nlohmann::json &j,GlobalVarObservation &v) {
    v={};v.int_key=j.value("int_key",0);read_optional(j,"found",v.found);read_optional(j,"value",v.value);
    v.string_key=j.value("string_key","");v.property=j.value("property","");v.error=j.value("error","");
}
void from_json(const nlohmann::json &j,InteractionSiteCandidate &c) {
    c={};
#define EM_PLAIN(name) c.name=j.value(#name,c.name)
    EM_PLAIN(identity);EM_PLAIN(source);EM_PLAIN(component_type);EM_PLAIN(observer_type);EM_PLAIN(provenance);
    EM_PLAIN(evidence);EM_PLAIN(error);EM_PLAIN(shape);EM_PLAIN(operation_kind);EM_PLAIN(action_method);
    EM_PLAIN(action_owner);EM_PLAIN(action_bound_to_core);EM_PLAIN(bound_to_trigger);EM_PLAIN(geometry_verified);
    EM_PLAIN(requested_operation_component);EM_PLAIN(operation_component_type);
    EM_PLAIN(usable_for_approach);EM_PLAIN(tested_player_point);EM_PLAIN(world_polygons);
#undef EM_PLAIN
    c.sampled_ms=j.value("sample_ms",std::uint64_t{});
#define EM_OPTIONAL(name) read_optional(j,#name,c.name)
    EM_OPTIONAL(trigger_id);EM_OPTIONAL(shape_value);EM_OPTIONAL(action_trigger_id);EM_OPTIONAL(region_trigger_id);
    EM_OPTIONAL(option_key);EM_OPTIONAL(component_uid);EM_OPTIONAL(observer_uid);
    EM_OPTIONAL(operation_component_uid);
    EM_OPTIONAL(local_anchor);EM_OPTIONAL(local_size);EM_OPTIONAL(local_check_offset);EM_OPTIONAL(local_radius);
    EM_OPTIONAL(world_anchor);EM_OPTIONAL(world_size);EM_OPTIONAL(world_radii);EM_OPTIONAL(world_radius);
    EM_OPTIONAL(world_rotation);EM_OPTIONAL(world_bounds_min);EM_OPTIONAL(world_bounds_max);
    EM_OPTIONAL(trigger_enabled);EM_OPTIONAL(component_enabled);EM_OPTIONAL(initialized);EM_OPTIONAL(started);
    EM_OPTIONAL(released);EM_OPTIONAL(interactive_direction_check);EM_OPTIONAL(player_direction_check);
    EM_OPTIONAL(check_radius);EM_OPTIONAL(check_height);EM_OPTIONAL(check_angle);EM_OPTIONAL(check_angle_offset);
    EM_OPTIONAL(line_of_sight_required);EM_OPTIONAL(leader_in_trigger_now);EM_OPTIONAL(raw_leader_in_trigger_now);
    EM_OPTIONAL(condition_succeeded);EM_OPTIONAL(check_succeeded_now);EM_OPTIONAL(locked);
    EM_OPTIONAL(has_logic_cooldown);EM_OPTIONAL(condition_failed);
#undef EM_OPTIONAL
}
void from_json(const nlohmann::json &j,InteractionSiteObservation &o) {
    o={};
    if(j.value("schema",0)!=1) {o.error="unsupported-interaction-observation-schema";return;}
#define EM_PLAIN(name) o.name=j.value(#name,o.name)
    EM_PLAIN(entity_id);EM_PLAIN(source);EM_PLAIN(error);EM_PLAIN(evidence);EM_PLAIN(truncated);
    EM_PLAIN(candidates);EM_PLAIN(nav_origin_verified);EM_PLAIN(player_sample_source);
#undef EM_PLAIN
    o.sampled_ms=j.value("sample_ms",std::uint64_t{});
#define EM_OPTIONAL(name) read_optional(j,#name,o.name)
    EM_OPTIONAL(entity_loaded);EM_OPTIONAL(trigger_collection_found);EM_OPTIONAL(trigger_component_count);
    EM_OPTIONAL(player_gameplay_position);EM_OPTIONAL(player_sample_world);EM_OPTIONAL(player_center_offset);
    EM_OPTIONAL(player_body_offset);EM_OPTIONAL(player_sample_radius);EM_OPTIONAL(player_sample_is_main_character);
#undef EM_OPTIONAL
}
nlohmann::json observation_json(const Observation &o) {
    auto j=component_json(o);
    j["schema"]=1;
#define EM_PLAIN(name) j[#name]=o.name
    EM_PLAIN(id);EM_PLAIN(sampled_ms);EM_PLAIN(resolved_entity_id);EM_PLAIN(components_truncated);
    EM_PLAIN(control_targets_conflict);EM_PLAIN(pending_server_info_type);EM_PLAIN(pending_server_cache_type);
    EM_PLAIN(level_template);EM_PLAIN(level_lookup_signatures);EM_PLAIN(manual_operation_component);
    EM_PLAIN(manual_operation_semantic);EM_PLAIN(map_var_binding_verified);EM_PLAIN(map_vars);
    EM_PLAIN(global_var_binding_verified);EM_PLAIN(global_vars);EM_PLAIN(actual_template);EM_PLAIN(core_type);EM_PLAIN(error);
#undef EM_PLAIN
    j["interaction"]=interaction_json(o.interaction);j["components"]=nlohmann::json::array();
    for(const auto &c:o.components)j["components"].push_back(component_json(c));
#define EM_OPTIONAL(name) j[#name]=optional_json(o.name)
    EM_OPTIONAL(control_targets);EM_OPTIONAL(node_found);EM_OPTIONAL(data_found);EM_OPTIONAL(data_valid);
    EM_OPTIONAL(server_destroyed);EM_OPTIONAL(entity_loaded);EM_OPTIONAL(level_data_found);EM_OPTIONAL(level_identity_matches);
    EM_OPTIONAL(pending_server_info_found);EM_OPTIONAL(level_map_key_count);EM_OPTIONAL(level_global_key_count);
    EM_OPTIONAL(entity_disabled);EM_OPTIONAL(entity_released);EM_OPTIONAL(info_locked_gameplay);
    EM_OPTIONAL(root_locked_gameplay);EM_OPTIONAL(root_locked_progress);EM_OPTIONAL(root_original_locked);
    EM_OPTIONAL(root_completely_uninteractable);EM_OPTIONAL(server_is_locked);EM_OPTIONAL(entity_is_locked);
    EM_OPTIONAL(progress_condition_present);EM_OPTIONAL(progress_condition_passes);EM_OPTIONAL(manual_operation_active);
    EM_OPTIONAL(server_state);EM_OPTIONAL(entity_property_state);EM_OPTIONAL(map_var_state);EM_OPTIONAL(map_var_is_locked);
    EM_OPTIONAL(global_var_state);EM_OPTIONAL(global_var_is_locked);EM_OPTIONAL(server_available_list);EM_OPTIONAL(available_list);
#undef EM_OPTIONAL
    return j;
}
void from_json(const nlohmann::json &j,Observation &o) {
    o={};
    if(j.value("schema",0)!=1) {o.error="unsupported-mechanism-observation-schema";return;}
    from_json(j,static_cast<ComponentObservation&>(o));
#define EM_PLAIN(name) o.name=j.value(#name,o.name)
    EM_PLAIN(id);EM_PLAIN(sampled_ms);EM_PLAIN(resolved_entity_id);EM_PLAIN(components_truncated);
    EM_PLAIN(control_targets_conflict);EM_PLAIN(pending_server_info_type);EM_PLAIN(pending_server_cache_type);
    EM_PLAIN(level_template);EM_PLAIN(level_lookup_signatures);EM_PLAIN(manual_operation_component);
    EM_PLAIN(manual_operation_semantic);EM_PLAIN(map_var_binding_verified);EM_PLAIN(map_vars);
    EM_PLAIN(global_var_binding_verified);EM_PLAIN(global_vars);EM_PLAIN(actual_template);EM_PLAIN(core_type);EM_PLAIN(error);
    EM_PLAIN(components);EM_PLAIN(interaction);
#undef EM_PLAIN
#define EM_OPTIONAL(name) read_optional(j,#name,o.name)
    EM_OPTIONAL(control_targets);EM_OPTIONAL(node_found);EM_OPTIONAL(data_found);EM_OPTIONAL(data_valid);
    EM_OPTIONAL(server_destroyed);EM_OPTIONAL(entity_loaded);EM_OPTIONAL(level_data_found);EM_OPTIONAL(level_identity_matches);
    EM_OPTIONAL(pending_server_info_found);EM_OPTIONAL(level_map_key_count);EM_OPTIONAL(level_global_key_count);
    EM_OPTIONAL(entity_disabled);EM_OPTIONAL(entity_released);EM_OPTIONAL(info_locked_gameplay);
    EM_OPTIONAL(root_locked_gameplay);EM_OPTIONAL(root_locked_progress);EM_OPTIONAL(root_original_locked);
    EM_OPTIONAL(root_completely_uninteractable);EM_OPTIONAL(server_is_locked);EM_OPTIONAL(entity_is_locked);
    EM_OPTIONAL(progress_condition_present);EM_OPTIONAL(progress_condition_passes);EM_OPTIONAL(manual_operation_active);
    EM_OPTIONAL(server_state);EM_OPTIONAL(entity_property_state);EM_OPTIONAL(map_var_state);EM_OPTIONAL(map_var_is_locked);
    EM_OPTIONAL(global_var_state);EM_OPTIONAL(global_var_is_locked);EM_OPTIONAL(server_available_list);EM_OPTIONAL(available_list);
#undef EM_OPTIONAL
}
} // namespace endfield_map::mechanisms
