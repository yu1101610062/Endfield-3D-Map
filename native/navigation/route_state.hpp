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
    std::set<std::uint64_t> unlocked;
    std::set<std::uint64_t> uncertain_unlocks;
    std::vector<Segment> remaining;
    remaining.reserve(route.segments.size());
    for (const auto &segment : route.segments) {
        if (segment.action == Action::activate) {
            const auto target = state(segment.device);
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
                        control->position.z != c.position.z)) conflicting = true;
                    control = &c;
                }
            if (target.availability == mechanisms::Availability::blocked ||
                (control && control->can_activate == mechanisms::TriState::no))
                mark(RouteAvailability::blocked, segment.device);
            else if (target.availability != mechanisms::Availability::closed || !target.permanent_unlock ||
                     !control || conflicting || !control->permanent_unlock ||
                     control->can_activate != mechanisms::TriState::yes)
            {
                mark(RouteAvailability::unknown, segment.device);
                uncertain_unlocks.insert(segment.device);
            }
            else if (std::hypot(control->position.x-segment.a.x, control->position.z-segment.a.z) > 1.51f ||
                     segment.a.y-control->position.y > 1.26f || control->position.y-segment.a.y > 2.01f)
                mark(RouteAvailability::blocked, segment.device);
            else unlocked.insert(segment.device);
        } else {
            for (auto id : {segment.device, segment.support_devices[0], segment.support_devices[1]}) {
                if (!id) continue;
                const auto d = state(id);
                if (id == segment.device && segment.action == Action::lift &&
                    d.availability == mechanisms::Availability::open && !mechanisms::stops_open(d, segment.stops)) {
                    mark(RouteAvailability::blocked, id);
                    continue;
                }
                if (d.availability == mechanisms::Availability::open ||
                    (d.availability == mechanisms::Availability::closed && d.permanent_unlock && unlocked.contains(id)))
                    continue;
                mark(d.availability == mechanisms::Availability::unknown ||
                     (d.availability == mechanisms::Availability::closed && uncertain_unlocks.contains(id))
                         ? RouteAvailability::unknown
                                                                          : RouteAvailability::blocked, id);
            }
        }
        remaining.push_back(segment);
    }
    if (result.activations_removed) route.segments = std::move(remaining);
    route.mechanisms_pending = result.availability != RouteAvailability::valid;
    return result;
}
} // namespace endfield_map::navigation
