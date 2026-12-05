#pragma once
#include "planner.hpp"
#include <map>
#include <set>

namespace endfield_map::navigation {
enum class RouteAvailability { valid, unknown, blocked };
struct RouteState {
    RouteAvailability availability = RouteAvailability::valid;
    std::uint64_t device = 0;
    bool activations_removed = false;
};
// Validate the remaining corridor, not every device in the scene. Mutating only
// this owned route copy also lets a real observed activation consume its event.
inline RouteState refresh_route_state(Route &route, const mechanisms::Snapshot *snapshot,
                                      std::string_view scene, std::uint64_t generation) {
    RouteState result;
    route.mechanisms_pending = false;
    if (!snapshot) return result; // legacy geometry diagnostics only
    route.mechanism_revision = snapshot->revision;
    std::map<std::uint64_t, mechanisms::DeviceState> states;
    const bool current = !snapshot->stale && snapshot->scene == scene && snapshot->generation == generation;
    if (current) for (const auto &s : snapshot->devices) {
        const auto [it, fresh] = states.emplace(s.id, s);
        if (!fresh && (it->second.availability != s.availability ||
                       it->second.permanent_unlock != s.permanent_unlock ||
                       it->second.available_stops != s.available_stops))
            it->second.availability = mechanisms::Availability::unknown;
    }
    auto state = [&](std::uint64_t id) {
        const auto found = states.find(id);
        return found == states.end() ? mechanisms::DeviceState{} : found->second;
    };
    auto mark = [&](RouteAvailability value, std::uint64_t id) {
        if (int(value) > int(result.availability)) { result.availability=value; result.device=id; }
    };
    std::set<std::uint64_t> unlocked(route.completed_transports.begin(),route.completed_transports.end());
    std::set<std::uint64_t> uncertain_unlocks;
    std::vector<Segment> remaining;
    remaining.reserve(route.segments.size());
    bool changed_segments=false;
    for (auto segment : route.segments) {
        const bool was_pending=segment.state_pending;
        const bool was_puzzle=segment.manual_puzzle;
        const auto was_instruction=segment.manual_action;
        segment.state_pending=false;
        segment.manual_puzzle=false;
        if (segment.action == Action::activate) {
            const auto target = state(segment.device);
            segment.manual_puzzle=target.manual_puzzle && target.availability!=mechanisms::Availability::open;
            if(segment.manual_puzzle) segment.manual_action=target.manual_action;
            if (target.availability == mechanisms::Availability::open) {
                result.activations_removed = true;
                continue; // only actual open state, never proximity, completes activation
            }
            const mechanisms::Control *control = nullptr;
            bool conflicting = false;
            if (current) for (const auto &c : snapshot->controls)
                if (c.id == segment.control && c.target == segment.device) {
                    if (control && (control->can_activate != c.can_activate ||
                        control->permanent_unlock != c.permanent_unlock ||
                        control->position.x != c.position.x || control->position.y != c.position.y ||
                        control->position.z != c.position.z || control->manual_puzzle != c.manual_puzzle ||
                        control->regions != c.regions)) conflicting = true;
                    control = &c;
                }
            if (target.availability == mechanisms::Availability::blocked ||
                (control && control->can_activate == mechanisms::TriState::no))
                mark(RouteAvailability::blocked, segment.device);
            else if ((target.availability != mechanisms::Availability::closed &&
                      !(target.manual_puzzle && target.availability==mechanisms::Availability::unknown)) ||
                     (!target.permanent_unlock && !target.manual_puzzle) ||
                     !control || conflicting || (!control->permanent_unlock && !control->manual_puzzle) ||
                     control->can_activate != mechanisms::TriState::yes)
            {
                mark(RouteAvailability::unknown, segment.device);
                segment.state_pending=true;
                uncertain_unlocks.insert(segment.device);
            }
            else if (control->manual_puzzle && !std::any_of(control->regions.begin(),control->regions.end(),
                       [&](const auto &r){return mechanisms::contains(r,{segment.a.x,segment.a.y,segment.a.z});}))
                mark(RouteAvailability::blocked, segment.device);
            else if (!control->manual_puzzle && (std::hypot(control->position.x-segment.a.x, control->position.z-segment.a.z) > 1.51f ||
                     segment.a.y-control->position.y > 1.26f || control->position.y-segment.a.y > 2.01f)
                     )
                mark(RouteAvailability::blocked, segment.device);
            else unlocked.insert(segment.device);
        } else {
            auto dependencies = segment.gates;
            dependencies.insert(dependencies.end(),
                                {segment.device, segment.support_devices[0], segment.support_devices[1]});
            for (auto id : dependencies) {
                if (!id) continue;
                const auto d = state(id);
                segment.manual_puzzle |= d.manual_puzzle && d.availability!=mechanisms::Availability::open;
                if (id == segment.device && segment.action == Action::lift &&
                    d.availability == mechanisms::Availability::open && !mechanisms::stops_open(d, segment.stops)) {
                    mark(RouteAvailability::blocked, id);
                    continue;
                }
                if (d.availability == mechanisms::Availability::open ||
                    ((d.availability == mechanisms::Availability::closed ||
                      (d.manual_puzzle && d.availability==mechanisms::Availability::unknown)) &&
                     (d.permanent_unlock || d.manual_puzzle) && unlocked.contains(id)))
                    continue;
                segment.state_pending=true;
                mark(d.availability == mechanisms::Availability::unknown ||
                     (d.availability == mechanisms::Availability::closed && uncertain_unlocks.contains(id))
                         ? RouteAvailability::unknown
                                                                          : RouteAvailability::blocked, id);
            }
        }
        changed_segments |= was_pending!=segment.state_pending || was_puzzle!=segment.manual_puzzle || was_instruction!=segment.manual_action;
        remaining.push_back(segment);
    }
    if (result.activations_removed || changed_segments) route.segments = std::move(remaining);
    route.mechanisms_pending = result.availability != RouteAvailability::valid;
    return result;
}
} // namespace endfield_map::navigation
