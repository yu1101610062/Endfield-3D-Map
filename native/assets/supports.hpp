#pragma once
#include "collision.hpp"
#include "prefab_support_geometry.hpp"

namespace endfield_map::assets {
inline constexpr unsigned support_generator_revision = 8;
inline constexpr std::uint64_t support_id_namespace = 0xe500000000000000ULL;
inline constexpr size_t support_byte_budget = 64u * 1024 * 1024;
struct SupportShape {
    ColliderShape collider;
    std::string name;
    std::uint32_t row = 0, shape = 0, flags = 0, layer = 0;
    // `layer` is the historical packed shape enabled/trigger/surface field,
    // not the actor's physical layer. Keep the two independent.
    std::uint32_t physics_layer = UINT32_MAX, tag = 0;
    std::uint64_t resource_group = 0;
    bool walkable = false;
    Json provenance = Json::object(), activation = Json::object();
};
std::uint64_t support_id(std::string_view scene, std::string_view chunk, unsigned row, unsigned shape);
std::vector<SupportShape> support_shapes(View init, View streaming, Json &counts, const Cancel & = {},
                                       const PrefabSupportPhysicsPolicy & = {});
// Native ECSCollider::Decode kind 4 layout. Decoding establishes geometry and
// metadata only: root loading/conditions still have to be resolved by the caller.
SupportShape decode_single_support_collider(View, std::uint64_t mesh);
bool supported_ecs_support_collider(const SupportShape &, const PrefabSupportPhysicsPolicy &);
bool walkable_ecs_support_collider(const SupportShape &, const PrefabSupportPhysicsPolicy &);
// Static floor recovery must be a subset of the full-solid static cache, as
// well as the character's current walkable physics policy.
bool static_support_collider(const SupportShape &, const PrefabSupportPhysicsPolicy &);
// Packed shape state is independent of the separately checked physical layer.
constexpr bool supported_dynamic_support(unsigned flags, unsigned layer) {
    return supported_stationary_support_options(flags) && (layer & 3u) == 1u;
}
// Produces upward triangles at <=46 degrees, joins shared edges and removes
// exact duplicates. Full collision is kept independently by SupportPatch.
std::vector<NavigationFace> support_faces(const std::vector<Point> &, const Cancel & = {});
void merge_coplanar_support_faces(std::vector<NavigationFace> &, const Cancel & = {});
size_t prune_small_planar_supports(std::vector<NavigationFace> &, float minimum_area, const Cancel & = {});
void remove_covered_support_faces(std::vector<SupportPatch> &, const Geometry &, Json &counts,
                                  const Cancel & = {}, float height_tolerance = .08f, float boundary_margin = 0.f,
                                  bool clip_partial = false);
void deduplicate_support_patches(std::vector<SupportPatch> &, Json &counts, const Cancel & = {});
// Prove the entire swept horizontal footprint, not only sampled centres or
// endpoint disks. Input faces must already belong to currently usable ground.
bool support_corridor_contains(const std::vector<NavigationFace> &, Point from, Point to,
                               float radius, float step_height);
// Build once for an active patch from its full (unpruned) collision. Querying
// the boundary of a connected surface proves horizontal body-footprint room;
// internal triangulation edges do not incorrectly reject a wide surface.
class SupportFootprintIndex {
    std::vector<NavigationFace> faces;
    std::vector<unsigned> components;
    std::vector<std::array<Point, 2>> boundaries;
    std::vector<unsigned> boundary_components;
    std::map<std::pair<int, int>, std::vector<unsigned>> face_cells, boundary_cells;
    std::vector<unsigned> large_faces, large_boundaries;

  public:
    explicit SupportFootprintIndex(const std::vector<Point> &collision, const Cancel & = {});
    bool contains(Point feet, float radius, float height_tolerance = .08f) const;
    // Continuous footprint coverage by the union of real nearby treads. Only
    // surfaces within the caller's existing step-height limit participate;
    // open gaps and narrow outside boundaries remain excluded.
    bool contains_steps(Point feet, float radius, float step_height) const;
    void append_corridor_faces(std::vector<NavigationFace> &, Point from, Point to, float radius,
                               Point offset = {}) const;
};
} // namespace endfield_map::assets
