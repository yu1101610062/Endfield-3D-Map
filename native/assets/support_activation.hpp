#pragma once
#include "scene.hpp"

namespace endfield_map::assets {
// LevelConfig grids are 128-world-unit XZ cells; height is intentionally not
// clipped. Visibility bounds only select candidates, never walkable geometry.
bool intersects_level_grids(Point low,Point high,const std::set<Coord> &);
using DynamicChunkKey=std::pair<std::uint32_t,std::uint32_t>; // SceneIndex, Chunk
std::set<DynamicChunkKey> dynamic_chunks_for_grids(const std::map<std::string,Bytes> &decoded_main,
    const std::set<Coord> &,Json &diagnostics,const Cancel &cancel={});
// decoded_main contains the whole world's uncompressed fb_main files. The
// packed ECS chunk number is an identity, never a phase or activation mask.
// Each result is keyed by the exact Init entity name, and contains
// resource_group (legacy packed chunk/blob), activation, and provenance. The
// authored SceneIndex is mandatory: chunk/blob indices repeat between streams.
std::map<std::string, Json> dynamic_activation(std::string_view scene,
                                               const std::map<std::string, Bytes> &decoded_main, View init,
                                               std::uint32_t chunk, std::uint32_t scene_index,
                                               const Cancel &cancel = {});
// Type-5 prefab resources use the same authored resource/group/root conditions
// as ECS bodies. Unknown internal shape selectors never acquire root_control.
// Visibility only selects broadphase candidates; callers must filter the final
// transformed physical body against the supplied LevelConfig grids again.
Json dynamic_prefab_support_models(std::string_view scene,
                                  const std::map<std::string, Bytes> &decoded_main,
                                  const std::set<Coord> *level_grids, Json &diagnostics,
                                  const Cancel &cancel = {});
} // namespace endfield_map::assets
