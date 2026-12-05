#pragma once
#include "interaction_types.hpp"
#include "capability.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace endfield_map::mechanisms {
// Map variables are resident client state, independent of entity streaming.
// Supply a decoded map id and one exact authored key; never invent an entity
// key or substitute the authored default value for an unread runtime value.
struct MapVarRequest {
    std::string map_id;
    std::optional<std::int32_t> int_key;
    std::string string_key;
    std::string property; // Optional authored entity-property binding.
};
struct MapVarObservation {
    MapVarRequest request;
    std::uint64_t sampled_ms = 0;
    std::optional<bool> synced, found;
    std::optional<std::int64_t> value;
    std::string resolved_string_key, resolved_property, source, error;
    // Request retains authored scene scope; the client API may index its
    // resident cache by the containing map instead of the current level id.
    std::string resolved_map_id, map_scope_source;
    std::string value_signature;
    std::vector<std::string> method_signatures;
};
// Dynamic streaming roots have authored logic identities, distinct from both
// interactive entity ids and transient streaming entity/slot ids. Absence from
// the current streaming range is not evidence that the resource is disabled.
struct ResourceRequest {
    std::string scene;
    std::uint64_t logic_id = 0;
};
struct ResourceObservation {
    ResourceRequest request;
    std::uint64_t sampled_ms = 0, resolved_entity_id = 0;
    std::optional<bool> scene_valid, scene_matches, identity_matches, loaded, scene_visible;
    // The game's common root/control-system decision, not physical streaming
    // presence. A registered but currently unloaded resource can be enabled.
    std::optional<bool> control_enabled, control_requires_default_scope;
    std::optional<bool> script_registered, script_enabled, script_requires_default_scope;
    std::optional<std::uint32_t> logic_state;
    std::string source, error;
};
struct GlobalVarObservation {
    std::int32_t int_key = 0;
    std::optional<bool> found;
    std::optional<std::int64_t> value;
    std::string string_key, property, error;
};
void to_json(nlohmann::json &, const MapVarRequest &);
void from_json(const nlohmann::json &, MapVarRequest &);
void to_json(nlohmann::json &, const MapVarObservation &);
void from_json(const nlohmann::json &, MapVarObservation &);
void to_json(nlohmann::json &, const ResourceRequest &);
void from_json(const nlohmann::json &, ResourceRequest &);
void to_json(nlohmann::json &, const ResourceObservation &);
void from_json(const nlohmann::json &, ResourceObservation &);
void to_json(nlohmann::json &, const GlobalVarObservation &);
void from_json(const nlohmann::json &, GlobalVarObservation &);
void from_json(const nlohmann::json &, InteractionSiteCandidate &);
void from_json(const nlohmann::json &, InteractionSiteObservation &);
struct Request {
    std::uint64_t id = 0;
    std::string kind;
    std::string template_id;
    std::uint64_t script_id = 0;
    std::uint32_t slot_id = 0;
    std::vector<MapVarRequest> map_var_bindings;
    std::vector<Capability> capabilities;
};
struct ComponentObservation {
    std::string component_type, requested_component, component_error;
    std::uint64_t component_sampled_ms = 0;
    std::optional<bool> component_found;
    std::optional<std::int32_t> logic_state;
    std::optional<bool> logic_interactable, expanded, logic_can_interact;
    std::optional<bool> logic_pass_show_options, can_trigger_by_button, has_electric_power;
    std::optional<bool> logic_initialized, logic_started, logic_released, logic_hidden, logic_paused, logic_enabled;
    std::optional<bool> lift_moving, switch_once, switch_requires_submission, switch_timed, door_view_settled;
    std::optional<std::int32_t> switch_target_state, lift_max_floor, platform_current_index, platform_target_index;
    std::optional<double> countdown;
    std::string door_model, door_view_state;
};
nlohmann::json component_json(const ComponentObservation &);
void from_json(const nlohmann::json &, ComponentObservation &);
// Raw observations only. In particular state=0/1 has no shared open/closed
// meaning across devices. Missing/unloaded/throwing reads remain nullopt.
struct Observation : ComponentObservation {
    std::uint64_t id = 0, sampled_ms = 0;
    std::uint64_t resolved_entity_id = 0;
    InteractionSiteObservation interaction;
    std::vector<ComponentObservation> components;
    bool components_truncated = false;
    // Effective client blackboard references, including inherited defaults.
    // nullopt means unavailable; an observed empty list means no recipients.
    std::optional<std::vector<std::uint64_t>> control_targets;
    bool control_targets_conflict = false;
    std::optional<bool> node_found, data_found, data_valid, server_destroyed, entity_loaded;
    std::optional<bool> level_data_found, level_identity_matches;
    std::optional<bool> pending_server_info_found;
    std::string pending_server_info_type, pending_server_cache_type;
    std::optional<std::int32_t> level_map_key_count, level_global_key_count;
    std::string level_template;
    std::vector<std::string> level_lookup_signatures;
    std::optional<bool> entity_disabled, entity_released, info_locked_gameplay;
    std::optional<bool> root_locked_gameplay, root_locked_progress, root_original_locked;
    std::optional<bool> root_completely_uninteractable;
    std::optional<bool> server_is_locked, entity_is_locked;
    std::optional<bool> progress_condition_present, progress_condition_passes;
    // Exact PaintingScrollComponent only: drawing/UI/settling/cleanup or its
    // global s_activeInteraction may hide shared eventual geometry despite a
    // completed map variable. A missing activity field stays unknown.
    std::optional<bool> manual_operation_active;
    std::string manual_operation_component, manual_operation_semantic;
    std::optional<std::int32_t> server_state, entity_property_state;
    std::optional<std::int32_t> map_var_state;
    std::optional<bool> map_var_is_locked;
    bool map_var_binding_verified = false;
    std::vector<MapVarObservation> map_vars;
    std::optional<std::int32_t> global_var_state;
    std::optional<bool> global_var_is_locked;
    bool global_var_binding_verified = false;
    std::vector<GlobalVarObservation> global_vars;
    std::optional<std::vector<std::int32_t>> server_available_list, available_list;
    std::string actual_template, core_type, error;
};
nlohmann::json observation_json(const Observation &);
void from_json(const nlohmann::json &, Observation &);
} // namespace endfield_map::mechanisms
