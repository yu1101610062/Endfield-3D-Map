#pragma once
#include "planner.hpp"
namespace endfield_map::navigation {
// Advance only on the existing 3D corridor. A different height at the same XZ
// does not count as following a walk segment. No new traversability is inferred.
std::shared_ptr<Route> follow_route(const Route &, Point player);
} // namespace endfield_map::navigation
