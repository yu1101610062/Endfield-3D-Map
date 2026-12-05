#pragma once
#include "scene.hpp"
#include "prefab_support_geometry.hpp"

namespace endfield_map::assets {
// Shared by prefab and ECS support extraction; never substitute built-in layers.
PrefabSupportPhysicsPolicy read_prefab_support_physics_policy(Installation &, const Cancel & = {});
// Resource model instances share the same root loading policy as ECS bodies.
// Decode immutable default physical geometry in the asset worker, not the game.
void append_prefab_supports(Installation &, const std::string &scene,
    const std::map<std::string, Bytes> &main_files, View string_paths, const std::map<int, Json> &map_configs,
    const std::set<Coord> *level_grids, std::vector<SupportPatch> &, Json &diagnostics,
    const Cancel & = {}, const PrefabSupportPhysicsPolicy & = {});
}
