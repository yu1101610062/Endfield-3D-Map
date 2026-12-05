#pragma once
#include "scene.hpp"
namespace endfield_map::assets {
inline constexpr unsigned effect_geometry_revision = 3;
using EffectAssetResolver = std::function<BundleFiles(const std::string &)>;
// Generic ECS graph decoder: IDs are in the dynamic namespace, never looked up
// in the gameplay entity registry. Preserves unsupported predicates and states.
Json dynamic_effect_models(const std::map<std::string, Bytes> &main_files,
                           const std::set<std::uint64_t> &wanted, const Cancel & = {});
void load_effect_geometry(Scene &, const std::map<std::string, Bytes> &main_files, View string_paths,
                          const Json &operation_config, const EffectAssetResolver &, const Cancel & = {},
                          const std::map<std::string, FileEntry> &authoring_files = {});
// Validate one complete projected state against exact prefab ancestor paths.
bool effect_surface_ready(const Json &navigation_hierarchy, const Json &projection, Json &witness);
// Collider pieces retain their own hierarchy, so mutually exclusive prefab
// branches cannot be mixed into one future floor or collision set.
struct EffectCollider {
    Json hierarchy = Json::object(), evidence = Json::object();
    std::vector<Point> collision;
    bool blocking = true, decoded = false;
};
struct EffectCollisionShape {
    std::vector<Point> collision;
    std::vector<NavigationFace> faces;
    Json evidence = Json::object();
    bool complete = false;
};
std::vector<Point> effect_transform_collision(const std::vector<Point> &, const Json &transform_chain,
                                              Point position, Point rotation, Point scale);
std::vector<EffectCollider> effect_mesh_colliders(const BundleFiles &, Point position, Point rotation,
                                                  Point scale, const Cancel & = {});
std::vector<EffectCollisionShape> project_effect_colliders(const std::vector<EffectCollider> &,
                                                           const Json &projection, const Cancel & = {});
Json effect_geometry_summary(const Scene &);
} // namespace endfield_map::assets
