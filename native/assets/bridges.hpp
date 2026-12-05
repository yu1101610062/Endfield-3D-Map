#pragma once
#include "scene.hpp"

namespace endfield_map::assets {
struct BridgeGeometry {
    std::vector<NavigationFace> faces;
    // Authoring snap volume and its conservative world-axis bounding box.
    // They locate bank candidates; they do not prove a boarding jump is possible.
    Point snap_extent_local{}, snap_extent{};
};
std::vector<DoorVolume> door_volumes(const BundleFiles &, Point position, Point rotation, Point scale,
                                   bool model_root_replaced = false);
DoorVolume door_envelope(const Json &, Point position, Point rotation, Point scale);
DoorVolume navigation_obstacle_box(const Json &, Point position, Point rotation, Point scale);

// Read the prefab's authored movable navigation surface in instance space.
// This establishes potential bridge geometry, not the live activation state.
// Unsupported references/layouts throw and must not produce an invented span.
// allow_inactive only exports a potential blueprint. Its complete ancestor
// activation must then be proved for a concrete future state by the caller.
BridgeGeometry bridge_navigation(const BundleFiles &prefab,
                                 const std::function<BundleFiles(const std::string &)> &resolve,
                                 Point instance_position, Point instance_euler,
                                 Point instance_scale = {1, 1, 1}, bool allow_inactive = false,
                                 bool model_root_replaced = false);
} // namespace endfield_map::assets
