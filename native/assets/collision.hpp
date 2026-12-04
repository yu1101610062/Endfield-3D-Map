#pragma once
#include "scene.hpp"
namespace endfield_map::assets {
inline constexpr unsigned collision_generator_revision = 1;
struct ColliderShape {
    Point position;
    std::array<std::array<float, 3>, 3> matrix;
    std::uint64_t mesh = 0;
    bool box = false;
};
struct CollisionWall {
    float x0, z0, x1, z1, low, high;
    std::uint32_t id, flags;
};
std::vector<CollisionWall> collision_walls(View);
// Decodes only base-partition, enabled non-trigger shapes with verified option bits.
std::vector<ColliderShape> collision_shapes(View init, View streaming, std::uint32_t version, Json &counts);
std::vector<Point> collision_mesh(const BundleFiles &, const std::string &mesh_name);
std::vector<Point> collision_box();
Point collision_transform(const ColliderShape &, Point);
std::map<std::uint64_t, std::string> collision_paths(View, const std::set<std::uint64_t> &);
void write_collision_cache(const std::filesystem::path &, std::string_view scene, std::uint32_t version,
                           const std::vector<Point> &triangles, const std::vector<CollisionWall> &walls = {});
bool collision_cache_matches(const std::filesystem::path &, std::string_view scene, std::uint32_t version);
} // namespace endfield_map::assets
