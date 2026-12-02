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
struct Focus {
    Point point;
    float weight;
};
struct Neighbourhood {
    std::vector<Focus> focus;
    std::vector<Point> level_gaps;
    unsigned exits = 0;
    float complexity = 0; // local branches, bends, elevation changes and competing floors, in [0, 1]
};

// Immutable after construction. Side walls can occlude the map but cannot be landing surfaces.
class Terrain {
  public:
    explicit Terrain(std::span<const assets::Vertex> triangles, std::span<const assets::Vertex> sides = {});
    Hit below(Point p, float allowance, float depth) const;
    Hit adjacent_level(Point surface) const;
    Hit landing(Point p, Point velocity) const;
    bool visible(Point surface, Point toward_camera) const;
    Neighbourhood around(Hit start, float radius, Point horizontal_velocity) const;

  private:
    struct Triangle {
        std::array<Point, 3> corners;
        Point center;
        std::array<int, 3> neighbours{-1, -1, -1};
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
