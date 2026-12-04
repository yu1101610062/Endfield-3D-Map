#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace endfield_map::mechanisms {
struct Request {
    std::uint64_t id = 0;
    std::string kind;
    std::string template_id;
};
// Raw observations only. In particular state=0/1 has no shared open/closed
// meaning across devices. Missing/unloaded/throwing reads remain nullopt.
struct Observation {
    std::uint64_t id = 0, sampled_ms = 0;
    std::optional<bool> node_found, data_found, data_valid, server_destroyed, entity_loaded;
    std::optional<bool> entity_disabled, entity_released, info_locked_gameplay;
    std::optional<bool> root_locked_gameplay, root_locked_progress, root_original_locked;
    std::optional<bool> root_completely_uninteractable, logic_interactable, expanded;
    std::optional<bool> logic_can_interact, logic_pass_show_options, can_trigger_by_button;
    std::optional<bool> has_electric_power;
    std::optional<bool> server_is_locked, entity_is_locked;
    std::optional<bool> progress_condition_present, progress_condition_passes;
    std::optional<bool> logic_initialized, logic_started, logic_released, logic_hidden, logic_paused, logic_enabled;
    std::optional<bool> lift_moving;
    std::optional<std::int32_t> server_state, logic_state, entity_property_state;
    std::optional<std::int32_t> lift_max_floor, platform_current_index, platform_target_index;
    std::optional<std::vector<std::int32_t>> server_available_list, available_list;
    std::optional<double> countdown;
    std::string actual_template, component_type, core_type, error;
};
} // namespace endfield_map::mechanisms
