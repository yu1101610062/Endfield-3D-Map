#pragma once
#include "collision.hpp"

namespace endfield_map::assets {
inline constexpr unsigned support_generator_revision = 2;
inline constexpr std::uint64_t support_id_namespace = 0xe500000000000000ULL;
inline constexpr size_t support_byte_budget = 64u * 1024 * 1024;
struct SupportShape {
    ColliderShape collider;
    std::string name;
    std::uint32_t row = 0, shape = 0, flags = 0, layer = 0;
    std::uint64_t resource_group = 0;
    bool walkable = false;
    Json provenance = Json::object(), activation = Json::object();
};
std::uint64_t support_id(std::string_view scene, std::string_view chunk, unsigned row, unsigned shape);
std::vector<SupportShape> support_shapes(View init, View streaming, Json &counts, const Cancel & = {});
// Conservative: no nonzero physics modifiers are accepted as standing surfaces.
constexpr bool supported_dynamic_support(unsigned flags, unsigned layer) {
    return flags == 0 && (layer & 3u) == 1u;
}
// Produces upward triangles at <=46 degrees, joins shared edges and removes
// exact duplicates. Full collision is kept independently by SupportPatch.
std::vector<NavigationFace> support_faces(const std::vector<Point> &, const Cancel & = {});
void remove_covered_support_faces(std::vector<SupportPatch> &, const Geometry &, Json &counts,
                                  const Cancel & = {});
void deduplicate_support_patches(std::vector<SupportPatch> &, Json &counts, const Cancel & = {});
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
};
} // namespace endfield_map::assets
