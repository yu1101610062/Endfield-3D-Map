#include "terrain.hpp"
#include <bit>
#include <numeric>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace endfield_map::auto_camera {
namespace {
constexpr float pi = 3.14159265f;
Point cross(Point a, Point b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
float axis(Point p, int i) {
    return i == 0 ? p.x : (i == 1 ? p.y : p.z);
}
struct Corner {
    std::int64_t x, y, z;
    bool operator==(const Corner &) const = default;
};
struct CornerHash {
    size_t operator()(Corner v) const {
        auto h = std::hash<std::int64_t>{};
        return h(v.x) * 73856093u ^ h(v.y) * 19349663u ^ h(v.z) * 83492791u;
    }
};
struct Edge {
    int a, b, face, side;
};
} // namespace

Terrain::Terrain(std::span<const assets::Vertex> triangles, std::span<const assets::Vertex> sides) {
    faces.reserve((triangles.size() + sides.size()) / 3);
    std::vector<Edge> edges;
    edges.reserve(triangles.size());
    std::unordered_map<Corner, int, CornerHash> corners;
    for (size_t at = 0; at + 2 < triangles.size(); at += 3) {
        std::array<Point, 3> p{triangles[at].position, triangles[at + 1].position,
                               triangles[at + 2].position};
        auto normal = cross(sub(p[1], p[0]), sub(p[2], p[0]));
        if (std::abs(normal.y) < .00001f)
            continue;
        int face = static_cast<int>(faces.size());
        faces.push_back({p, mul(add(add(p[0], p[1]), p[2]), 1.f / 3)});
        faces.back().color = triangles[at].color;
        std::array<int, 3> ids;
        for (int i = 0; i < 3; ++i) {
            Corner k{std::llround(p[i].x * 100), std::llround(p[i].y * 100), std::llround(p[i].z * 100)};
            ids[i] = corners.try_emplace(k, static_cast<int>(corners.size())).first->second;
        }
        for (int i = 0; i < 3; ++i) {
            auto [a, b] = std::minmax(ids[i], ids[(i + 1) % 3]);
            edges.push_back({a, b, face, i});
        }
    }
    std::sort(edges.begin(), edges.end(),
              [](const Edge &a, const Edge &b) { return std::tie(a.a, a.b) < std::tie(b.a, b.b); });
    for (size_t a = 0; a < edges.size();) {
        size_t b = a + 1;
        while (b < edges.size() && edges[b].a == edges[a].a && edges[b].b == edges[a].b)
            ++b;
        // A shared 3D edge is a portal. Coincident XZ projections or point contact are not.
        if (b - a == 2) {
            auto &e = edges[a], &f = edges[a + 1];
            faces[e.face].neighbours[e.side] = f.face;
            faces[f.face].neighbours[f.side] = e.face;
        } else if (b - a > 2) {
            // Overlapping map chunks can duplicate a face. Cross to the opposite side of the
            // edge, choosing the gentlest change of slope at a multi-way seam.
            for (size_t i = a; i < b; ++i) {
                auto &e = edges[i];
                auto &p = faces[e.face].corners;
                auto start = p[e.side], along = sub(p[(e.side + 1) % 3], start);
                auto normal = cross(along, sub(faces[e.face].center, start));
                float best = 0;
                for (size_t j = a; j < b; ++j) {
                    auto &other = edges[j];
                    auto n = cross(along, sub(faces[other.face].center, start));
                    if (normal.y * n.y >= 0)
                        continue;
                    float agreement = -dot(normal, n) / std::max(.000001f, length(n));
                    if (agreement > best) {
                        best = agreement;
                        faces[e.face].neighbours[e.side] = other.face;
                    }
                }
            }
        }
        a = b;
    }
    walkable_count = static_cast<int>(faces.size());
    for (size_t i = 0; i + 2 < sides.size(); i += 3) {
        std::array<Point, 3> p{sides[i].position, sides[i + 1].position, sides[i + 2].position};
        faces.push_back({p, mul(add(add(p[0], p[1]), p[2]), 1.f / 3)});
    }
    order.resize(faces.size());
    std::iota(order.begin(), order.end(), 0);
    if (!order.empty())
        build_node(0, static_cast<int>(order.size()));
}

int Terrain::build_node(int begin, int end) {
    Point lo{INFINITY, INFINITY, INFINITY}, hi{-INFINITY, -INFINITY, -INFINITY};
    for (int i = begin; i < end; ++i)
        for (auto p : faces[order[i]].corners) {
            lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
            hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
        }
    int index = static_cast<int>(nodes.size());
    nodes.push_back({{lo, hi}, begin, end});
    if (end - begin > 8) {
        auto extent = sub(hi, lo);
        int split = extent.x >= extent.z ? 0 : 2;
        if (extent.y > axis(extent, split))
            split = 1;
        int mid = begin + (end - begin) / 2;
        std::nth_element(order.begin() + begin, order.begin() + mid, order.begin() + end, [&](int a, int b) {
            return axis(faces[a].center, split) < axis(faces[b].center, split);
        });
        nodes[index].left = build_node(begin, mid);
        nodes[index].right = build_node(mid, end);
    }
    return index;
}

std::size_t Terrain::storage_bytes() const {
    return faces.capacity() * sizeof(Triangle) + order.capacity() * sizeof(int) +
           nodes.capacity() * sizeof(Node);
}

Hit Terrain::trace(Point origin, Point direction, float limit, bool any_hit) const {
    if (nodes.empty() || limit <= 0)
        return {};
    Hit hit;
    const Point inv{direction.x ? 1 / direction.x : 0, direction.y ? 1 / direction.y : 0,
                    direction.z ? 1 / direction.z : 0};
    // Median splits bound the depth to log2(number of triangles).
    std::array<int, 64> stack{0};
    int count = 1;
    while (count) {
        auto &node = nodes[stack[--count]];
        float near_t = 0, far_t = limit;
        for (int i = 0; i < 3; ++i) {
            float o = axis(origin, i), inv_d = axis(inv, i);
            float lo = axis(node.bounds.lo, i) - .001f, hi = axis(node.bounds.hi, i) + .001f;
            if (inv_d == 0) {
                if (o < lo || o > hi) {
                    far_t = -1;
                    break;
                }
            } else {
                float a = (lo - o) * inv_d, b = (hi - o) * inv_d;
                near_t = std::max(near_t, std::min(a, b));
                far_t = std::min(far_t, std::max(a, b));
            }
        }
        if (near_t > far_t)
            continue;
        if (node.left >= 0) {
            stack[count++] = node.left;
            stack[count++] = node.right;
            continue;
        }
        for (int i = node.begin; i < node.end; ++i) {
            int id = order[i];
            if (!any_hit && id >= walkable_count)
                continue;
            auto &p = faces[id].corners;
            auto e1 = sub(p[1], p[0]), e2 = sub(p[2], p[0]), h = cross(direction, e2);
            float det = dot(e1, h);
            if (std::abs(det) < .000001f)
                continue;
            auto s = sub(origin, p[0]), q = cross(s, e1);
            float u = dot(s, h) / det, v = dot(direction, q) / det, t = dot(e2, q) / det;
            if (u < -.00002f || v < -.00002f || u + v > 1.00002f || t < 0 || t > limit)
                continue;
            hit = {id, add(origin, mul(direction, t))};
            if (any_hit)
                return hit;
            limit = t;
        }
    }
    return hit;
}

Hit Terrain::below(Point p, float allowance, float depth) const {
    p.y += allowance;
    return trace(p, {0, -1, 0}, depth + allowance);
}
bool Terrain::intersects_segment(Point from, Point to) const {
    auto delta = sub(to, from);
    float distance = length(delta);
    return distance > .0001f && bool(trace(from, mul(delta, 1.f / distance), distance, true));
}
void Terrain::append_compute(std::vector<ComputeNode> &out, std::vector<ComputeTriangle> &triangles,
                             const assets::Cancel &cancel) const {
    if (nodes.empty()) return;
    auto append = [&](auto &&self, int index) -> void {
        const auto &n = nodes[index];
        const auto at = out.size();
        if((at & 4095)==0) assets::cancellation(cancel);
        out.push_back({n.bounds.lo, 0, n.bounds.hi, 0, 0});
        if (n.left >= 0) { self(self, n.left); self(self, n.right); }
        else {
            out[at].begin = static_cast<std::uint32_t>(triangles.size());
            out[at].count = n.end - n.begin;
            for (int i = n.begin; i < n.end; ++i) {
                const auto &p = faces[order[i]].corners;
                triangles.push_back({p[0], 0, p[1], 0, p[2], 0});
            }
        }
        out[at].skip = static_cast<std::uint32_t>(out.size());
    };
    append(append, 0);
}
bool Terrain::overlaps_bounds(Point lo, Point hi) const {
    if (nodes.empty() || lo.x > hi.x || lo.y > hi.y || lo.z > hi.z)
        return false;
    // Same balanced tree and expansion as trace(). Stop at a leaf rather than
    // applying a different triangle tolerance that could reject a trace hit.
    std::array<int, 64> stack{0};
    int count = 1;
    while (count) {
        const auto &node = nodes[stack[--count]];
        if (hi.x < node.bounds.lo.x - .001f || lo.x > node.bounds.hi.x + .001f ||
            hi.y < node.bounds.lo.y - .001f || lo.y > node.bounds.hi.y + .001f ||
            hi.z < node.bounds.lo.z - .001f || lo.z > node.bounds.hi.z + .001f)
            continue;
        if (node.left < 0)
            return true;
        stack[count++] = node.left;
        stack[count++] = node.right;
    }
    return false;
}
bool FloorPatch::covers(Hit feet) const {
    return feet && std::abs(feet.point.y - origin.y) < .65f && length(sub(feet.point, origin)) < 6 &&
           std::binary_search(ids.begin(), ids.end(), feet.face);
}

FloorPatch Terrain::floor_patch(Hit feet) const {
    FloorPatch patch;
    if (!feet || feet.face >= walkable_count)
        return patch;
    patch.origin = feet.point;
    constexpr float band = 2.25f, range = 42.f;
    constexpr size_t budget = 1800;
    std::unordered_set<int> seen{feet.face};
    patch.ids.push_back(feet.face);
    for (size_t i = 0; i < patch.ids.size(); ++i) {
        const auto &face = faces[patch.ids[i]];
        for (int j = 0; j < 3 && patch.ids.size() < budget; ++j) {
            int next = face.neighbours[j];
            if (next < 0 || seen.contains(next))
                continue;
            Point a = face.corners[j], b = face.corners[(j + 1) % 3];
            // The shared edge itself must intersect this storey. Parallel
            // decks and paths back through a different storey cannot join it.
            if (std::min(a.y, b.y) > feet.point.y + band || std::max(a.y, b.y) < feet.point.y - band ||
                length(sub(faces[next].center, feet.point)) > range)
                continue;
            seen.insert(next);
            patch.ids.push_back(next);
        }
    }
    std::sort(patch.ids.begin(), patch.ids.end());
    for (int id : patch.ids) {
        const auto &face = faces[id];
        // Clip sloping triangles at both height limits. An edge generated by
        // clipping is a contour too, even when the ramp runs on beyond it.
        struct Corner2 {
            Point p;
            int incoming;
        };
        std::array<Corner2, 6> polygon{}, clipped{};
        int count = 3;
        for (int j = 0; j < 3; ++j)
            polygon[j] = {face.corners[j], face.neighbours[(j + 2) % 3]};
        for (float side : {-1.f, 1.f}) {
            int n = 0;
            for (int i = 0; i < count; ++i) {
                auto a = polygon[(i + count - 1) % count], b = polygon[i];
                float da = side * (a.p.y - feet.point.y) - band, db = side * (b.p.y - feet.point.y) - band;
                if ((da > 0) != (db > 0))
                    clipped[n++] = {add(a.p, mul(sub(b.p, a.p), da / (da - db))), da > 0 ? -1 : b.incoming};
                if (db <= 0)
                    clipped[n++] = b;
            }
            polygon = clipped;
            count = n;
        }
        for (int j = 2; j < count; ++j)
            patch.fill.push_back({polygon[0].p, polygon[j - 1].p, polygon[j].p});
        for (int j = 0; j < count; ++j)
            if (!seen.contains(polygon[j].incoming))
                patch.outline.push_back({polygon[(j + count - 1) % count].p, polygon[j].p});
    }
    return patch;
}
bool Terrain::visible(Point p, Point toward_camera) const {
    p.y += .18f;
    return !trace(p, toward_camera, 950, true);
}
FloorColumn Terrain::floor_column(Point p) const {
    FloorColumn result{p, {}};
    if (nodes.empty())
        return result;
    auto bounds = nodes.front().bounds;
    float bottom = bounds.lo.y - 1, top = bounds.hi.y + 1;
    // trace excludes side skirts. Advance past seams and duplicate coplanar chunks.
    while (bottom < top && result.crossings.size() < 256) {
        auto hit = trace({p.x, bottom, p.z}, {0, 1, 0}, top - bottom);
        if (!hit)
            break;
        result.crossings.push_back({hit.point.y, faces[hit.face].color});
        bottom = hit.point.y + .35f;
    }
    return result;
}
NearbyLevels Terrain::stacked_levels(Point p, float range) const {
    constexpr float gap = 2.5f;
    return {trace({p.x, p.y + gap, p.z}, {0, 1, 0}, range), trace({p.x, p.y - gap, p.z}, {0, -1, 0}, range)};
}
Hit Terrain::adjacent_level(Point p) const {
    auto [upper, lower] = stacked_levels(p);
    if (upper && (!lower || upper.point.y - p.y < p.y - lower.point.y))
        return upper;
    return lower;
}
NearbyLevels Terrain::nearby_levels(Point player) const {
    // Shafts often have no static face directly below the car. Probe out to the
    // sides as well. These are height references, not reachable destinations.
    NearbyLevels levels;
    auto sample = [&](Point offset) {
        for (float sign : {-1.f, 1.f}) {
            auto &best = sign > 0 ? levels.above : levels.below;
            Point from = add(player, offset);
            from.y += sign * .5f;
            auto hit = trace(from, {0, sign, 0}, 41.5f);
            if (hit && (!best || length(sub(hit.point, player)) < length(sub(best.point, player))))
                best = hit;
        }
    };
    sample({});
    for (int i = 0; i < 16; ++i) {
        float angle = i * (2 * pi / 16);
        Point dir{std::cos(angle), 0, std::sin(angle)};
        for (float radius : {2.f, 4.f, 7.f, 11.f, 16.f, 22.f})
            sample(mul(dir, radius));
    }
    return levels;
}
Hit Terrain::landing(Point p, Point velocity) const {
    // A short ballistic forecast is only a framing hint. The actual feet can land anywhere.
    constexpr float gravity = 20.f, step = .12f;
    auto previous = p;
    for (int i = 1; i <= 24; ++i) {
        float t = step * i;
        auto next = add(p, mul(velocity, t));
        next.y -= .5f * gravity * t * t;
        auto delta = sub(next, previous);
        if (delta.y < 0) {
            float distance = length(delta);
            if (auto hit = trace(previous, mul(delta, 1 / distance), distance))
                return hit;
        }
        previous = next;
    }
    return {};
}

Neighbourhood Terrain::around(Hit start, float radius, Point velocity) const {
    Neighbourhood result;
    if (!start)
        return result;
    // Keep representatives by physical distance and bearing, independent of mesh tessellation.
    constexpr int sectors = 16;
    struct Sample {
        Point point;
        float distance = 0;
    };
    std::array<Sample, sectors> near_ring{}, far_ring{}, detail_ring{};
    float low = start.point.y, high = start.point.y;
    unsigned junction_mask = 0;
    auto collect = [&](Point p) {
        auto delta = sub(p, start.point);
        float d = length(delta);
        if (d < 1 || d > radius)
            return;
        auto angle = std::atan2(delta.z, delta.x);
        int sector = static_cast<int>(std::floor(angle * (sectors / (2 * pi)) + .5f) + sectors) % sectors;
        if (d >= 13 && d <= 23)
            junction_mask |= 1u << sector;
        // Use the same physical neighbourhood at all running speeds and mesh resolutions.
        if (d <= 18) {
            low = std::min(low, p.y);
            high = std::max(high, p.y);
            if (d > detail_ring[sector].distance)
                detail_ring[sector] = {p, d};
        }
        auto &slot = d <= radius * .53f ? near_ring[sector] : far_ring[sector];
        if (d > slot.distance)
            slot = {p, d};
    };
    using Entry = std::pair<float, int>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> pending;
    std::unordered_map<int, float> costs;
    pending.emplace(0.f, start.face);
    costs.emplace(start.face, 0.f);
    constexpr size_t visit_budget = 4000;
    size_t visited = 0;
    while (!pending.empty() && visited < visit_budget) {
        auto [cost, id] = pending.top();
        pending.pop();
        if (cost > costs.at(id))
            continue;
        ++visited;
        auto &face = faces[id];
        collect(face.center);
        for (int j = 0; j < 3; ++j) {
            auto a = face.corners[j], b = face.corners[(j + 1) % 3], portal = mul(add(a, b), .5f);
            collect(a);
            collect(portal);
            // Large polygons also need interior samples when every corner lies outside the view.
            auto origin = id == start.face ? start.point : face.center;
            auto ray = sub(portal, origin);
            float span = length(ray);
            if (span > 12)
                for (float distance = 8; distance < std::min(span, 2 * radius); distance += 8)
                    collect(add(origin, mul(ray, distance / span)));
            int next = face.neighbours[j];
            if (next < 0)
                continue;
            auto from = id == start.face ? start.point : face.center;
            float nc = cost + length(sub(portal, from)) + length(sub(faces[next].center, portal));
            if (nc > radius * 1.35f)
                continue;
            auto [it, inserted] = costs.try_emplace(next, nc);
            if (inserted || nc + .001f < it->second) {
                it->second = nc;
                pending.emplace(nc, next);
            }
        }
    }
    const unsigned rotated = ((junction_mask << 1) | (junction_mask >> (sectors - 1))) & 0xffff;
    unsigned entrances = junction_mask & ~rotated;
    result.exits = std::popcount(entrances);
    float bend = 0;
    if (result.exits == 2) {
        // The midpoint of each occupied angular run estimates the two road directions.
        auto bearing = [&](int first) {
            int width = 1;
            while (junction_mask & (1u << ((first + width) % sectors)))
                ++width;
            return (first + .5f * (width - 1)) * (2 * pi / sectors);
        };
        int first = std::countr_zero(entrances), second = std::countr_zero(entrances & (entrances - 1));
        bend = .76f * std::clamp((std::cos(bearing(first) - bearing(second)) + .92f) / .92f, 0.f, 1.f);
    }
    float layers = 0;
    auto probe_level = [&](Point p, float distance) {
        if (auto other = adjacent_level(p)) {
            auto gap = sub(other.point, p);
            result.layers.push_back({p, other.point});
            float proximity = 1 - .35f * std::clamp((std::abs(gap.y) - 5.f) / 19.f, 0.f, 1.f);
            layers = std::max(layers, proximity * (1 - .42f * distance / 18.f));
        }
    };
    probe_level(start.point, 0);
    for (const auto &sample : detail_ring)
        if (sample.distance > 0)
            probe_level(sample.point, sample.distance);
    // A deck sandwiched between two floors warrants a close view even when
    // the upper one lies beyond the short-range probes used for junctions.
    auto stack = stacked_levels(start.point, 42);
    float coverage = std::min(1.f, float(result.layers.size()) / 9.f);
    result.crowding = stack.above && stack.below ? 1.f : layers * (.55f + .45f * coverage);
    float junction = result.exits >= 3 ? std::min(1.f, .84f + .12f * (result.exits - 3)) : 0.f;
    float relief = .72f * std::clamp((high - low - 2.5f) / 7.f, 0.f, 1.f);
    float overlap = std::max(layers, result.crowding);
    result.vertical_interest = std::max(relief, overlap);
    result.complexity = 1 - (1 - junction) * (1 - bend) * (1 - relief) * (1 - overlap);
    float speed = std::hypot(velocity.x, velocity.z);
    for (int i = 0; i < sectors; ++i) {
        auto &near = near_ring[i], &far = far_ring[i];
        if (result.complexity > .4f && detail_ring[i].distance > 0 &&
            near.distance > detail_ring[i].distance + 5)
            result.focus.push_back({detail_ring[i].point, 1.3f});
        if (near.distance > 0)
            result.focus.push_back({near.point, 1});
        if (far.distance == 0 || (result.exits >= 3 && near.distance > 0))
            continue;
        auto delta = sub(far.point, start.point);
        float ahead = (delta.x * velocity.x + delta.z * velocity.z) /
                      std::max(1.f, speed * std::hypot(delta.x, delta.z));
        if (near.distance == 0 || speed < 1 || ahead > -.35f)
            result.focus.push_back({far.point, .65f + .35f * std::max(0.f, ahead)});
    }
    return result;
}
} // namespace endfield_map::auto_camera
