#pragma once
#include "scene.hpp"
namespace endfield_map::assets {
inline constexpr unsigned collision_generator_revision = 2;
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
// Shared across ECS single/compound bodies and prefab physical colliders.
// These verified ColliderOptions affect camera dithering, stair treatment,
// travel-pole queries, following, or the InvisibleBridge floor/safe-point tag.
// They do not remove the standing surface. All other bits need independent
// semantics: in particular MovableBase must not invent a stationary platform.
inline constexpr unsigned stationary_support_option_mask =
    0x2u | 0x2000u | 0x4000u | 0x10000u | 0x20000u | 0x40000u | 0x400000u;
constexpr bool supported_stationary_support_options(unsigned flags) {
    return !(flags & ~stationary_support_option_mask);
}
// Only static boxes have verified non-zero modifiers. An unknown bit excludes
// the entire shape, even when combined with a known modifier.
constexpr bool supported_static_collider(bool box, unsigned layer, unsigned flags) {
    constexpr unsigned box_modifiers = 0x2 | 0x4 | 0x8 | 0x100 | 0x200 | 0x800 | 0x1000 | 0x8000 |
                                       0x10000 | 0x20000 | 0x40000 | 0x80000;
    return (layer & 3u) == 1u && (flags == 0 || (box && !(flags & ~box_modifiers)));
}
std::vector<ColliderShape> collision_shapes(View init, View streaming, Json &counts);
std::vector<Point> collision_mesh(const BundleFiles &, const std::string &mesh_name);
std::vector<Point> collision_box();
Point collision_transform(const ColliderShape &, Point);
std::map<std::uint64_t, std::string> collision_paths(View, const std::set<std::uint64_t> &);
void write_collision_cache(const std::filesystem::path &, std::string_view scene, std::uint32_t version,
                           const std::vector<Point> &triangles, const std::vector<CollisionWall> &walls = {});
bool collision_cache_matches(const std::filesystem::path &, std::string_view scene, std::uint32_t version);
} // namespace endfield_map::assets
