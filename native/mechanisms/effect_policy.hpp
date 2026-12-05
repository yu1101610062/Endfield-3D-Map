#pragma once
#include "state.hpp"
#include "reader_types.hpp"
#include "authoring.hpp"
#include "assets/scene.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <string_view>

namespace endfield_map::mechanisms {
struct EffectEligibility {
    Availability availability = Availability::unknown;
    TriState can_plan_manual = TriState::unknown;
    std::string reason;
};

namespace effect_policy_detail {
inline bool fresh(std::uint64_t sampled, std::uint64_t now) {
    return sampled && now >= sampled && now - sampled <= 6000;
}
inline bool finite(assets::Point p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}
inline bool geometry_valid(const assets::EffectGeometry &effect) {
    if (!effect.id || !effect.source_entity || !effect.dynamic_entity ||
        !effect.effect_binding_verified || !effect.transform_verified ||
        !effect.geometry_verified || !effect.geometry_ready_verified ||
        !finite(effect.position) || !finite(effect.rotation) || !finite(effect.scale) ||
        !effect.scale.x || !effect.scale.y || !effect.scale.z ||
        (effect.faces.empty() && effect.collision.empty()) || effect.collision.size() % 3)
        return false;
    for (const auto &face : effect.faces) {
        if (face.count < 3 || face.count > face.points.size() || face.area >= 32) return false;
        for (unsigned i = 0; i < face.count; ++i) if (!finite(face.points[i])) return false;
    }
    return std::all_of(effect.collision.begin(), effect.collision.end(), finite);
}
struct Predicate {
    std::string key;
    std::int64_t value = 0;
};
inline std::optional<Predicate> completion_predicate(const assets::Json &condition) {
    if (!condition.is_object()) return {};
    const auto string_is = [&](const char *key, std::string_view expected) {
        const auto found = condition.find(key);
        return found != condition.end() && found->is_string() && found->get<std::string>() == expected;
    };
    if (!string_is("kind", "map_var") || !string_is("scope", "current-map") ||
        !string_is("compare", "eq")) return {};
    const auto key = condition.find("key_name"), value = condition.find("value");
    if (key == condition.end() || !key->is_string() || key->get_ref<const std::string &>().empty() ||
        value == condition.end() || !value->is_number_integer()) return {};
    if (value->is_number_unsigned() && value->get<std::uint64_t>() >
        static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)())) return {};
    return Predicate{key->get<std::string>(), value->get<std::int64_t>()};
}
inline Availability current_state(const Predicate &predicate,
                                  std::span<const MapVarObservation> variables,
                                  std::uint64_t now, std::string_view scene) {
    // The predicate is scoped to this scene. A same-name variable in another
    // map, an authored default, or an unsynchronized read proves nothing.
    if (scene.empty()) return Availability::unknown;
    std::uint64_t latest = 0;
    std::optional<std::int64_t> value;
    bool invalid = false;
    for (const auto &variable : variables) {
        if (variable.request.map_id != scene || !fresh(variable.sampled_ms, now)) continue;
        const bool key_match = variable.request.string_key == predicate.key ||
            (variable.request.string_key.empty() && variable.request.int_key &&
             variable.resolved_string_key == predicate.key);
        if (!key_match) continue;
        if (variable.sampled_ms > latest) {
            latest = variable.sampled_ms;
            value.reset();
            invalid = false;
        } else if (variable.sampled_ms < latest) continue;
        const bool valid = variable.synced == true && variable.found == true && variable.value &&
            variable.error.empty() &&
            (variable.resolved_string_key.empty() || variable.resolved_string_key == predicate.key);
        if (!valid || (value && value != variable.value)) invalid = true;
        if (valid) value = variable.value;
    }
    if (!value || invalid) return Availability::unknown;
    return *value == predicate.value ? Availability::open : Availability::closed;
}
inline bool identity_matches(const assets::EffectGeometry &effect, const Observation &source) {
    if (source.id != effect.source_entity || !source.resolved_entity_id ||
        source.data_valid != true || source.actual_template.empty() || !effect.references.is_object()) return false;
    const auto script=effect.references.find("source_script_id"),slot=effect.references.find("source_slot_id");
    const auto unsigned_integer=[](const assets::Json &value) {
        return value.is_number_integer() && (value.is_number_unsigned() || value.get<std::int64_t>()>=0);
    };
    if(script!=effect.references.end() || slot!=effect.references.end()) {
        if(script==effect.references.end() || slot==effect.references.end() ||
           !unsigned_integer(*script) || !unsigned_integer(*slot) ||
           !script->get<std::uint64_t>() || slot->get<std::uint64_t>()>(std::numeric_limits<std::uint32_t>::max)() ||
           !effect.references.contains("source_template_id") ||
           authoring::script_key(script->get<std::uint64_t>(),slot->get<std::uint32_t>())!=source.id)
            return false;
    } else if(source.resolved_entity_id!=effect.source_entity) return false;
    // Current schemas carry the source template in references. Older recipes
    // still require the exact live entity ID and a valid nonempty identity;
    // when the authored template is available, it must match exactly.
    const auto expected = effect.references.find("source_template_id");
    if (expected == effect.references.end()) return true;
    return expected->is_string() && !expected->get_ref<const std::string &>().empty() &&
           expected->get_ref<const std::string &>() == source.actual_template;
}
inline bool activity_matches(const assets::EffectGeometry &effect,const Observation &source) {
    const auto declaration=effect.references.find("operation_activity");
    if(declaration==effect.references.end() || !declaration->is_object())return false;
    const auto component=declaration->value("component","");
    const auto semantic=declaration->value("semantic","");
    return !component.empty() && semantic=="exclusive_manual_session" &&
        source.manual_operation_component==component && source.manual_operation_semantic==semantic;
}
inline const ComponentObservation *operation_component(const assets::EffectGeometry &effect,
                                                       const Observation &source,std::uint64_t now) {
    const auto expected=effect.references.value("entry_component","");
    if(expected.empty())return nullptr;
    const ComponentObservation *found=nullptr;
    for(const auto &component:source.components) if(component.requested_component==expected) {
        if(found || component.component_found!=true || component.component_type!=expected ||
           !fresh(component.component_sampled_ms,now))return nullptr;
        found=&component;
    }
    if(found)return found;
    // Legacy/core samples already have entity-level freshness checked by the
    // caller. A different primary core must not stand in for an absent entry.
    return source.component_type==expected ? &source : nullptr;
}
inline TriState manual_prerequisites(const Observation &source) {
    // These are observed progression/gameplay restrictions, not the player's
    // current distance, button offer, or whether the puzzle is already solved.
    if (source.server_destroyed == true || source.entity_disabled == true ||
        source.entity_released == true || source.root_locked_gameplay == true ||
        source.root_locked_progress == true || source.root_original_locked == true ||
        source.root_completely_uninteractable == true || source.info_locked_gameplay == true ||
        source.server_is_locked == true || source.entity_is_locked == true ||
        source.map_var_is_locked == true || source.global_var_is_locked == true ||
        source.progress_condition_passes == false || source.has_electric_power == false)
        return TriState::no;
    if (source.entity_loaded != true || source.entity_disabled != false ||
        source.entity_released != false || source.root_locked_gameplay != false ||
        source.root_locked_progress != false || source.root_original_locked != false ||
        source.root_completely_uninteractable != false || source.info_locked_gameplay != false ||
        !(source.progress_condition_present == false || source.progress_condition_passes == true) ||
        source.logic_initialized != true || source.logic_started != true ||
        source.logic_released != false || source.logic_hidden != false || source.logic_paused != false ||
        source.logic_enabled == false)
        return TriState::unknown;
    // Item submission and timed lifetimes need additional proofs not supplied
    // by these raw observations. Reversible is not the same as timed: a drawing
    // that the user may clear later can still be planned as a manual operation.
    if (source.switch_requires_submission == true || source.switch_timed == true)
        return TriState::unknown;
    return TriState::yes;
}
inline EffectEligibility current_model_state(const assets::EffectGeometry &effect,
                                              const Observation *source,std::uint64_t now) {
    EffectEligibility result;
    result.can_plan_manual=TriState::no; // A state binding is not an operation.
    result.reason="dynamic-model-current-state-unconfirmed";
    const auto &condition=effect.conditions;
    const auto binding=effect.references.value("current_state_binding",assets::Json::object());
    if(!binding.is_object() || binding.value("component","")!=
            "Beyond.Gameplay.Core.InteractiveCommonPerformComponent" ||
       binding.value("property","")!="state" || binding.value("model_id","")!=effect.model_id ||
       effect.model_id.empty() || condition.value("kind","")!="entity_property" ||
       condition.value("key_name","")!="state" || condition.value("compare","")!="eq" ||
       !condition.contains("value") || !condition["value"].is_number_integer())return result;
    const auto &value=condition["value"];
    if((value.is_number_unsigned() && value.get<std::uint64_t>()>INT32_MAX) ||
       (!value.is_number_unsigned() && (value.get<std::int64_t>()<INT32_MIN || value.get<std::int64_t>()>INT32_MAX)))return result;
    if(!source || !fresh(source->sampled_ms,now) || source->id!=effect.source_entity)return result;
    std::optional<std::int32_t> state;
    if(source->entity_loaded==true && identity_matches(effect,*source)) {
        if(source->entity_disabled!=false || source->entity_released!=false ||
           source->server_destroyed==true)return result;
        state=source->entity_property_state;
    } else if(source->entity_loaded!=true && source->level_identity_matches==true &&
              source->data_valid!=false && source->server_destroyed!=true &&
              source->entity_disabled!=true && source->entity_released!=true &&
              !source->logic_state && source->component_type.empty() && source->core_type.empty() &&
              !source->level_template.empty() &&
              source->level_template==effect.references.value("source_template_id","") &&
              (source->actual_template.empty() || source->actual_template==source->level_template)) {
        state=source->map_var_binding_verified?source->map_var_state:
              source->global_var_binding_verified?source->global_var_state:std::nullopt;
    }
    if(!state)return result;
    for(const auto observed:{source->entity_property_state,source->server_state,source->logic_state,
            source->map_var_binding_verified?source->map_var_state:std::nullopt,
            source->global_var_binding_verified?source->global_var_state:std::nullopt})
        if(observed && observed!=state) {
            result.reason="dynamic-model-state-update-conflict";return result;
        }
    if(*state!=value.get<std::int32_t>()) {
        result.availability=Availability::closed;result.reason="bound-current-model-state-differs";return result;
    }
    if(source->entity_loaded==true) {
        // An owner property can update before an existing controller finishes
        // its transition. The existing read-only view observer supplies the
        // actual model and settled state; do not substitute the initial form.
        if(source->door_model!=effect.model_id || source->door_view_settled!=true)return result;
        bool matching=false;
        const auto projection=effect.evidence.value("future_state",assets::Json::object()).value("projection",assets::Json::object());
        for(const auto &shape:projection.value("shapes",assets::Json::array()))
            matching|=!source->door_view_state.empty() && shape.value("state","")==source->door_view_state;
        if(!matching)return result;
        result.reason="bound-current-model-settled-view";
    } else {
        // A streamed-out controller will initialize from the bound resident
        // property. Only an immediate, proved initialization path is usable.
        if(binding.value("initial_state_immediate",false)!=true)return result;
        result.reason="resident-state-bound-initial-model-form";
    }
    result.availability=Availability::open;
    return result;
}
} // namespace effect_policy_detail

// The caller supplies observations from its current scene/generation snapshot.
// This function checks prerequisites and future shape proof, not whether the
// player can reach the real operation region before the effect exists.
inline EffectEligibility evaluate_effect(const assets::EffectGeometry &effect,
                                         const Observation *source,
                                         std::span<const MapVarObservation> variables,
                                         std::uint64_t now, std::string_view scene_id) {
    using namespace effect_policy_detail;
    EffectEligibility result;
    if (scene_id.empty()) {
        result.reason = "effect-scene-unconfirmed";
        return result;
    }
    if (!geometry_valid(effect)) {
        result.reason = "effect-binding-or-future-geometry-unverified";
        return result;
    }
    if(effect.references.contains("current_state_binding"))
        return current_model_state(effect,source,now);
    const auto predicate = completion_predicate(effect.conditions);
    if (!predicate) {
        result.reason = "effect-completion-predicate-unsupported";
        return result;
    }
    result.availability = current_state(*predicate, variables, now, scene_id);
    // A loaded operation can temporarily hide/clear its normal geometry while
    // its UI or settling sequence runs. Its synchronized completion variable
    // describes the eventual form, not that intermediate physical state.
    // Unloaded sources retain the independent resident-variable interpretation.
    if (result.availability == Availability::open && source && source->entity_loaded == true &&
        (!fresh(source->sampled_ms, now) || !identity_matches(effect, *source) ||
         !activity_matches(effect,*source) || source->manual_operation_active != false))
        result.availability = Availability::unknown;
    if (!source || !fresh(source->sampled_ms, now) || !identity_matches(effect, *source)) {
        result.reason = "effect-source-identity-or-freshness-unconfirmed";
        return result;
    }
    const auto entry=operation_component(effect,*source,now);
    if(!entry) {
        result.reason="manual-operation-component-unconfirmed";
        return result;
    }
    Observation operation=*source;
    static_cast<ComponentObservation&>(operation)=*entry;
    result.can_plan_manual = manual_prerequisites(operation);
    if (result.can_plan_manual == TriState::yes)
        result.reason = result.availability == Availability::open ? "effect-open-manual-prerequisites-met" :
            "manual-puzzle-prerequisites-met-future-shape-verified";
    else if (result.can_plan_manual == TriState::no)
        result.reason = "manual-puzzle-prerequisite-blocked";
    else result.reason = "manual-puzzle-prerequisites-unconfirmed";
    // Deliberately independent of completion_verified/current availability.
    // A known future bridge can be planned before its puzzle is completed or
    // its runtime surface is streamed in. The caller adds an operation step.
    return result;
}
} // namespace endfield_map::mechanisms
