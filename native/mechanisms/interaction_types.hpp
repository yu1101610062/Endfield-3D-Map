#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace endfield_map::mechanisms {
using InteractionVector = std::array<float, 3>;
using InteractionRotation = std::array<float, 4>; // Unity x, y, z, w.

// Geometry comes from the loaded interaction observer, never the authored
// entity origin. World reconstruction follows the observer's overlap test.
// It is an approach region, not proof that a walkable point inside is reachable.
struct InteractionSiteCandidate {
    std::string identity, source, component_type, observer_type, provenance;
    std::string operation_kind; // Observed trigger subtype, not a claimed effect.
    std::string requested_operation_component, operation_component_type;
    std::optional<std::uint64_t> operation_component_uid;
    std::string action_method, action_owner;
    // Wire-compatible name: core is the exact operation-owning component, not
    // necessarily Entity.interactiveCoreCom. Delegate.Target must be this instance.
    bool action_bound_to_core = false;
    std::vector<std::string> evidence;
    std::string error, shape;
    std::optional<std::int32_t> trigger_id, shape_value;
    // ClickTrigger.triggerId selects the action delegate. PropertyStateData's
    // triggerId independently selects the physical MultiTrigger region.
    std::optional<std::int32_t> action_trigger_id, region_trigger_id;
    std::optional<std::int32_t> option_key;
    std::optional<std::uint64_t> component_uid, observer_uid;
    std::uint64_t sampled_ms = 0;
    bool bound_to_trigger = false, geometry_verified = false, usable_for_approach = false;
    // Identity follows the operation binding as well as the observer: several
    // operations may share geometry but have different eligibility conditions.
    std::optional<InteractionVector> local_anchor, local_size, local_check_offset;
    std::optional<double> local_radius;
    std::optional<InteractionVector> world_anchor, world_size, world_radii;
    std::optional<double> world_radius;
    std::optional<InteractionRotation> world_rotation;
    // Polyline overlap is the intersection of this WORLD AABB and the union
    // of cached convex polygons projected into world XZ. Vertex Y is the AABB
    // mid-height, not a walkable surface; bounds Y tests the player body sample.
    std::vector<std::vector<InteractionVector>> world_polygons;
    std::optional<InteractionVector> world_bounds_min, world_bounds_max;
    std::optional<bool> trigger_enabled, component_enabled, initialized, started, released;
    std::optional<bool> interactive_direction_check, player_direction_check;
    std::optional<double> check_radius, check_height, check_angle, check_angle_offset;
    // Unknown until a dedicated ray/visibility requirement is observed. A
    // direction predicate alone must not be relabelled as line of sight.
    std::optional<bool> line_of_sight_required;
    // Current-player proximity/combined eligibility is explicitly transient.
    // false must never be interpreted as a permanent progression lock.
    std::optional<bool> leader_in_trigger_now, raw_leader_in_trigger_now;
    std::optional<bool> condition_succeeded, check_succeeded_now, locked, has_logic_cooldown;
    std::optional<bool> condition_failed;
    // The observer tests a character body sample plus radius, not necessarily
    // the navigation feet coordinate. No body-to-feet offset is guessed here.
    std::string tested_player_point = "body-sample-unresolved";
};

struct InteractionSiteObservation {
    std::uint64_t entity_id = 0, sampled_ms = 0;
    std::string source, error;
    std::vector<std::string> evidence;
    std::optional<bool> entity_loaded, trigger_collection_found;
    std::optional<std::int32_t> trigger_component_count;
    // The game's observer samples GameplayCenterManager channel 3. In normal
    // mode this is the cached actor position + its live CENTER_OFFSET, with
    // live CENTER_RADIUS. External/frozen/uninitialized state remains unknown.
    std::optional<InteractionVector> player_gameplay_position, player_sample_world;
    std::optional<double> player_center_offset, player_sample_radius;
    std::optional<bool> player_sample_is_main_character;
    // Same-sample current-character identity/position comparison. This never
    // reuses a delta across a party switch, frame, or streamed observation.
    bool nav_origin_verified = false;
    std::optional<InteractionVector> player_body_offset;
    std::string player_sample_source;
    bool truncated = false;
    std::vector<InteractionSiteCandidate> candidates;
};
} // namespace endfield_map::mechanisms
