#pragma once
#include "connections.hpp"

namespace endfield_map::assets {
struct PrefabSupportPhysicsPolicy {
    std::uint32_t walkable_layers = 0, collidable_layers = 0, resource_version = 0;
};
struct PrefabSupportGeometry {
    // All character-collidable bodies, including non-walkable blocking layers.
    std::vector<Point> collision;
    // Full bodies in walkable AND collidable layers. Re-transform these bodies
    // before support_faces when the instance has a different rotation/scale;
    // transforming only the old upward faces would miss a newly upward side.
    std::vector<Point> standing_collision;
    std::vector<NavigationFace> faces;
    Json diagnostics = Json::object();
    bool complete = false;
};

// Resolve only the prefab's own hierarchy and exact authored mesh PPtrs. The
// supplied TRS replaces the serialized root TRS, as ModelViewPart does; child
// transforms remain authored. This never establishes runtime activation. The
// caller must bind the explicit physics profile to the installed asset version;
// a missing (zero-version) profile remains incomplete, never defaults to all layers.
PrefabSupportGeometry decode_prefab_support_geometry(
    const BundleFiles &, const std::string &path, const AssetDependencyResolver &,
    Point position, Point rotation, Point scale, const Cancel & = {},
    const PrefabSupportPhysicsPolicy & = {});

// The same hierarchy/shape decoder accepts an already decoded object table for
// deterministic regression tests and offline inspection. Rows are
// {file:string,id:int64,type:int,data:object}; the resolver receives an exact
// serialized owner file, one-based external file ID (zero is local), and mesh
// object ID. It must return cooked local triangle geometry, never render bounds.
using PrefabSupportMeshResolver =
    std::function<std::vector<Point>(const std::string &, int, std::int64_t)>;
PrefabSupportGeometry decode_prefab_support_objects(
    const Json &objects, const PrefabSupportMeshResolver &, Point position,
    Point rotation, Point scale, const Cancel & = {}, const PrefabSupportPhysicsPolicy & = {});
} // namespace endfield_map::assets
