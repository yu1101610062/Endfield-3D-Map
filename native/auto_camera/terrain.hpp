#pragma once
#include "presentation/view.hpp"
#include <span>

namespace endfield_map::auto_camera {
using assets::Point;
using presentation::add;
using presentation::dot;
using presentation::mul;
using presentation::sub;
inline float length(Point p) {
    return std::sqrt(dot(p, p));
}
struct Hit {
    int face = -1;
    Point point;
    explicit operator bool() const {
        return face >= 0;
    }
};
struct NearbyLevels {
    Hit above, below;
};
struct FloorCrossing {
    float y;
    std::uint32_t color;
};
struct FloorColumn {
    Point origin;
    std::vector<FloorCrossing> crossings; // bottom to top at the player's XZ
};
// Only walkable faces connected to the actual contact, within its height band.
struct FloorPatch {
    Point origin;
    std::vector<int> ids;
    std::vector<std::array<Point, 3>> fill;
    std::vector<std::array<Point, 2>> outline;
    bool covers(Hit feet) const;
};
struct Focus {
    Point point;
    float weight;
};
struct LayerSample {
    Point surface, other;
};
struct Neighbourhood {
    std::vector<Focus> focus;
    std::vector<LayerSample> layers;
    unsigned exits = 0;
    float crowding = 0;
    float vertical_interest = 0; // nearby overlapping decks or a climb, independent of junction count
    float complexity = 0;        // local branches, bends, elevation changes and competing floors, in [0, 1]
};

// Immutable after construction. Side walls can occlude the map but cannot be landing surfaces.
class Terrain {
  public:
    // Stackless, pre-order BVH for the optional compute backend. No GPU ownership here.
    struct ComputeNode { Point lo; std::uint32_t skip; Point hi; std::uint32_t begin;
                         std::uint32_t count, padding[3]{}; };
    struct ComputeTriangle { Point a; float pad0 = 0; Point b; float pad1 = 0; Point c; float pad2 = 0; };
    void append_compute(std::vector<ComputeNode> &, std::vector<ComputeTriangle> &,
                        const assets::Cancel &cancel = {}) const;
    explicit Terrain(std::span<const assets::Vertex> triangles, std::span<const assets::Vertex> sides = {});
    Hit below(Point p, float allowance, float depth) const;
    Hit adjacent_level(Point surface) const;
    NearbyLevels stacked_levels(Point surface, float range = 24.f) const;
    FloorColumn floor_column(Point p) const;
    NearbyLevels nearby_levels(Point player) const;
    FloorPatch floor_patch(Hit feet) const;
    Hit landing(Point p, Point velocity) const;
    bool visible(Point surface, Point toward_camera) const;
    bool intersects_segment(Point from, Point to) const;
    // Conservative BVH broad phase; true only means a leaf box may overlap.
    bool overlaps_bounds(Point lo, Point hi) const;
    std::size_t storage_bytes() const; // owned vector capacity, excluding allocator metadata
    Neighbourhood around(Hit start, float radius, Point horizontal_velocity) const;

  private:
    struct Triangle {
        std::array<Point, 3> corners;
        Point center;
        std::array<int, 3> neighbours{-1, -1, -1};
        std::uint32_t color = 0;
    };
    struct Box {
        Point lo, hi;
    };
    struct Node {
        Box bounds;
        int begin, end, left = -1, right = -1;
    };
    std::vector<Triangle> faces;
    int walkable_count = 0;
    std::vector<int> order;
    std::vector<Node> nodes;
    int build_node(int begin, int end);
    Hit trace(Point origin, Point direction, float limit, bool any_hit = false) const;
};
} // namespace endfield_map::auto_camera
