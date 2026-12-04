#pragma once
#include "state.hpp"
#include "reader_types.hpp"
#include "assets/scene.hpp"
#include <algorithm>
#include <charconv>
#include <map>
#include <memory>

namespace endfield_map::mechanisms {
struct Definition {
    Request request;
    Position position;
};
struct QueryPlan {
    std::string scene;
    std::uint64_t generation = 0;
    std::uint32_t version = 0;
    std::vector<Request> requests;
    std::map<std::uint64_t, Definition> definitions;
};
inline std::shared_ptr<const QueryPlan> query_plan(const assets::Json &metadata, std::uint64_t generation) {
    auto plan = std::make_shared<QueryPlan>();
    plan->scene = metadata.value("scene_id", "");
    plan->generation = generation;
    plan->version = metadata.value("resource_version", 0u);
    for (const auto &m : metadata.value("mechanisms", assets::Json::array())) {
        const auto kind = m.value("kind", "");
        if (kind != "bridge" && kind != "rope" && kind != "lift" && kind != "platform" &&
            kind != "jump" && kind != "switch" && kind != "door") continue;
        if (!m.contains("entity_id") || !m["entity_id"].is_string()) continue;
        const auto text = m["entity_id"].get<std::string>();
        std::uint64_t id = 0;
        auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), id);
        if (error != std::errc{} || end != text.data() + text.size() || !id) continue;
        const auto p = m.at("position").get<std::array<float, 3>>();
        if (!std::all_of(p.begin(), p.end(), [](float x) { return std::isfinite(x); })) continue;
        Definition definition{{id, kind, m.value("template_id", "")}, {p[0], p[1], p[2]}};
        plan->definitions.emplace(id, std::move(definition));
    }
    for (const auto &[id, definition] : plan->definitions) plan->requests.push_back(definition.request);
    return plan;
}
inline bool no_lock(const Observation &o) {
    return o.entity_loaded == true && o.entity_disabled == false && o.entity_released == false &&
           o.root_locked_gameplay == false && o.root_locked_progress == false &&
           o.root_original_locked == false && o.root_completely_uninteractable == false &&
           o.info_locked_gameplay == false && o.has_electric_power != false &&
           o.server_is_locked != true && o.entity_is_locked != true &&
           (o.progress_condition_present == false || o.progress_condition_passes == true) &&
           o.logic_initialized == true && o.logic_started == true && o.logic_released == false &&
           o.logic_hidden == false && o.logic_paused == false && o.logic_enabled != false;
}
inline DeviceState classify(const Definition &d, const Observation &o, std::uint32_t version,
                            std::uint64_t now) {
    DeviceState result; result.id = d.request.id;
    result.raw_state = o.logic_state.value_or(o.server_state.value_or(-1));
    result.evidence = o.logic_state ? "loaded-client-component" : o.server_state ? "client-server-data" : "unavailable";
    if (version != 29286495 || o.id != result.id || !o.sampled_ms || now < o.sampled_ms ||
        now - o.sampled_ms > 6000 || o.data_valid != true ||
        o.actual_template != d.request.template_id) return result;
    if (o.server_destroyed == true || o.entity_disabled == true || o.entity_released == true) {
        result.availability = Availability::blocked;
        return result;
    }
    // A pending state update must not be treated as already applied geometry.
    if ((o.logic_state && o.server_state && *o.logic_state != *o.server_state) ||
        (o.logic_state && o.entity_property_state && *o.logic_state != *o.entity_property_state))
        return result;
    const auto &type = o.component_type.empty() ? o.core_type : o.component_type;
    const bool loaded = o.entity_loaded == true;
    const bool unlocked = no_lock(o);
    if (unlocked && o.logic_can_interact == true) result.can_activate = TriState::yes;
    else if (o.root_locked_gameplay == true || o.root_locked_progress == true ||
             o.root_original_locked == true || o.info_locked_gameplay == true ||
             o.server_is_locked == true || o.entity_is_locked == true ||
             o.progress_condition_passes == false)
        result.can_activate = TriState::no;
    const bool ordinary_bridge = d.request.kind == "bridge" &&
        (type == "Beyond.Gameplay.Core.RainbowMushroomComponent" || (!loaded &&
         (d.request.template_id == "int_rainbow_mushroom" ||
          d.request.template_id == "int_rainbow_mushroom_25m" ||
          d.request.template_id == "int_rainbow_mushroom_35m")));
    const bool rope = d.request.kind == "rope" &&
        (type == "Beyond.Gameplay.Core.InteractiveVerticalRopeComponent" ||
         (!loaded && d.request.template_id.starts_with("int_rope_port")));
    if (ordinary_bridge || rope) {
        result.permanent_unlock = true;
        if (result.raw_state == 0) result.availability = Availability::closed;
        if (result.raw_state == 1) result.availability = Availability::open;
        return result;
    }
    // Timed bridges need travel-time validation, so even a currently expanded
    // surface cannot be promised as a persistent connection by this planner.
    if (type == "Beyond.Gameplay.Core.RainbowMushroomTimeLimited") {
        result.evidence = o.expanded ? (*o.expanded ? "timed-expanded" : "timed-retracted") : "timed-unknown";
        return result;
    }
    if (!loaded || !unlocked) return result;
    // These states are floors/positions, not a Boolean open flag. A confirmed
    // callable device remains usable at floor zero; never use state!=0 here.
    if (d.request.kind == "lift" && type == "Beyond.Gameplay.Core.LifterCoreComponent") {
        // A floor mask constrains each boarding/alighting pair separately.
        const auto &floors = o.available_list ? o.available_list : o.server_available_list;
        const bool consistent = !o.available_list || !o.server_available_list ||
                                 *o.available_list == *o.server_available_list;
        if (consistent && floors && o.lift_max_floor && *o.lift_max_floor > 1 &&
            floors->size() == static_cast<std::size_t>(*o.lift_max_floor) &&
            std::all_of(floors->begin(), floors->end(), [](int enabled) { return enabled == 0 || enabled == 1; }) &&
            o.logic_state && *o.logic_state >= 0 && *o.logic_state < *o.lift_max_floor) {
            result.availability = Availability::open;
            result.available_stops = *floors;
        }
    } else if (d.request.kind == "platform" && type == "Beyond.Gameplay.Core.ManualMovePlatformComponent") {
        if (o.logic_state && *o.logic_state >= 0 && o.platform_current_index &&
            *o.platform_current_index >= 0 && o.platform_target_index && *o.platform_target_index >= 0)
            result.availability = Availability::open;
    } else if (d.request.kind == "jump" &&
               (type == "Beyond.Gameplay.Core.JumpMushroomComponent" ||
                type == "Beyond.Gameplay.Core.SpringJumpMachineComponent")) {
        if (o.logic_can_interact == true) result.availability = Availability::open;
    } else if (d.request.kind == "switch" && o.logic_can_interact == true) {
        result.availability = Availability::open;
    }
    // A lift/platform's floor, motion and current interaction offer are not
    // permanent-unlock controls. Their operability is evaluated above.
    if (d.request.kind == "lift" || d.request.kind == "platform") result.can_activate = TriState::unknown;
    return result;
}
inline bool same_semantics(const Snapshot &a, const Snapshot &b) {
    if (a.scene != b.scene || a.generation != b.generation || a.devices.size() != b.devices.size() ||
        a.controls.size() != b.controls.size()) return false;
    for (std::size_t i = 0; i < a.devices.size(); ++i) {
        const auto &x = a.devices[i]; const auto &y = b.devices[i];
        if (x.id != y.id || x.availability != y.availability || x.can_activate != y.can_activate ||
            x.permanent_unlock != y.permanent_unlock || x.available_stops != y.available_stops) return false;
    }
    for (std::size_t i = 0; i < a.controls.size(); ++i) {
        const auto &x = a.controls[i]; const auto &y = b.controls[i];
        if (x.id != y.id || x.target != y.target || x.can_activate != y.can_activate ||
            x.permanent_unlock != y.permanent_unlock || x.position.x != y.position.x ||
            x.position.y != y.position.y || x.position.z != y.position.z) return false;
    }
    return true;
}
inline std::shared_ptr<const Snapshot> interpret(const QueryPlan &plan,
    const std::vector<Observation> &observations, std::uint64_t now, const Snapshot *previous = nullptr) {
    auto next = std::make_shared<Snapshot>();
    next->scene = plan.scene; next->generation = plan.generation; next->received_ms = now;
    for (std::size_t i = 0; i < plan.requests.size(); ++i) {
        const auto &d = plan.definitions.at(plan.requests[i].id);
        DeviceState state; state.id = d.request.id;
        if (i < observations.size()) state = classify(d, observations[i], plan.version, now);
        next->devices.push_back(state);
        // Ordinary bridge mushrooms and upper rope ports are the interaction
        // objects themselves. Their authored position is the actual switch side.
        const bool upper_rope = d.request.kind == "rope" &&
            d.request.template_id.starts_with("int_rope_port") &&
            d.request.template_id.find("bottom") == std::string::npos;
        if (state.permanent_unlock && (d.request.kind == "bridge" || upper_rope))
            next->controls.push_back({d.request.id, d.request.id, d.position,
                                      state.can_activate, true});
    }
    next->revision = previous ? previous->revision + !same_semantics(*previous, *next) : 1;
    return next;
}
} // namespace endfield_map::mechanisms
