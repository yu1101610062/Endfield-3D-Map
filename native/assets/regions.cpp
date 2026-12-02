#include "scene.hpp"
#include <cmath>
#include <queue>
#include <tuple>

namespace endfield_map::assets {
namespace {
using Key = std::array<int, 4>;
using Quantized = std::array<std::int64_t, 3>;
struct Boundary {
    unsigned face, a, b;
};
constexpr unsigned palette[][3] = {{100, 174, 190}, {181, 137, 104}, {137, 166, 112}, {151, 139, 191},
                                   {187, 115, 132}, {94, 166, 147},  {155, 176, 197}, {191, 168, 104},
                                   {111, 138, 196}, {181, 143, 174}, {143, 186, 166}, {191, 154, 129}};
std::array<float, 3> rgb(unsigned i) {
    if (i < 12)
        return {float(palette[i][0]), float(palette[i][1]), float(palette[i][2])};
    const double hue = std::fmod(i * .61803398875, 1.) * 6;
    const int sector = int(hue);
    const float f = float(hue - sector), v = .78f, p = v * (1 - .48f), q = v * (1 - .48f * f),
                t = v * (1 - .48f * (1 - f));
    std::array<float, 3> c;
    switch (sector) {
    case 0:
        c = {v, t, p};
        break;
    case 1:
        c = {q, v, p};
        break;
    case 2:
        c = {p, v, t};
        break;
    case 3:
        c = {p, q, v};
        break;
    case 4:
        c = {t, p, v};
        break;
    default:
        c = {v, p, q};
        break;
    }
    for (auto &x : c)
        x *= 255;
    return c;
}
unsigned color(unsigned i, float brightness = 1, float alpha = 1) {
    auto c = rgb(i);
    return unsigned(std::clamp(c[0] * brightness, 0.f, 255.f)) |
           (unsigned(std::clamp(c[1] * brightness, 0.f, 255.f)) << 8) |
           (unsigned(std::clamp(c[2] * brightness, 0.f, 255.f)) << 16) | (unsigned(alpha * 255) << 24);
}
Quantized quantize(Point p) {
    return {std::llround(p.x * 100.), std::llround(p.y * 100.), std::llround(p.z * 100.)};
}
} // namespace
RenderMesh make_mesh(const Geometry &geometry, const Cancel &cancel) {
    RenderMesh out;
    out.low = {INFINITY, INFINITY, INFINITY};
    out.high = {-INFINITY, -INFINITY, -INFINITY};
    if (geometry.faces.empty()) {
        out.low = out.high = {};
        return out;
    }
    for (auto &f : geometry.faces)
        for (auto p : f.points) {
            out.low.x = std::min(out.low.x, p.x);
            out.low.y = std::min(out.low.y, p.y);
            out.low.z = std::min(out.low.z, p.z);
            out.high.x = std::max(out.high.x, p.x);
            out.high.y = std::max(out.high.y, p.y);
            out.high.z = std::max(out.high.z, p.z);
        }
    float cell = std::clamp(std::max(out.high.x - out.low.x, out.high.z - out.low.z) / 6, 24.f, 120.f),
          height = std::clamp((out.high.y - out.low.y) / 7, 10.f, 24.f);
    std::vector<Key> face_keys;
    std::map<Key, unsigned> regions;
    for (auto &f : geometry.faces) {
        Point p;
        for (auto v : f.points) {
            p.x += v.x;
            p.y += v.y;
            p.z += v.z;
        }
        float n = float(f.points.size());
        Key k{int(std::floor(p.x / n / cell)), int(std::floor(p.y / n / height)),
              int(std::floor(p.z / n / cell)), int(f.area)};
        face_keys.push_back(k);
        regions.emplace(k, 0);
    }
    unsigned next = 0;
    std::vector<Key> keys;
    for (auto &[key, id] : regions) {
        id = next++;
        keys.push_back(key);
    }
    std::vector<unsigned> face_regions;
    for (auto key : face_keys)
        face_regions.push_back(regions.at(key));
    std::vector<std::set<unsigned>> graph(regions.size()), saturation(regions.size());
    std::map<Quantized, std::set<unsigned>> vertices;
    std::map<std::pair<Quantized, Quantized>, std::vector<Boundary>> edges;
    std::vector<std::array<float, 3>> lo(regions.size(), {INFINITY, INFINITY, INFINITY}),
        hi(regions.size(), {-INFINITY, -INFINITY, -INFINITY});
    for (unsigned i = 0; i < geometry.faces.size(); ++i) {
        if (i % 2048 == 0)
            cancellation(cancel);
        auto region = face_regions[i];
        auto &face = geometry.faces[i];
        for (unsigned j = 0; j < face.points.size(); ++j) {
            auto p = face.points[j];
            auto q = quantize(p);
            for (auto other : vertices[q])
                if (other != region) {
                    graph[region].insert(other);
                    graph[other].insert(region);
                }
            vertices[q].insert(region);
            auto end = quantize(face.points[(j + 1) % face.points.size()]);
            auto edge = std::minmax(q, end);
            edges[{edge.first, edge.second}].push_back({i, j, unsigned((j + 1) % face.points.size())});
            std::array<float, 3> xyz{p.x, p.y, p.z};
            for (int axis = 0; axis < 3; ++axis) {
                lo[region][axis] = std::min(lo[region][axis], xyz[axis]);
                hi[region][axis] = std::max(hi[region][axis], xyz[axis]);
            }
        }
    }
    for (unsigned i = 0; i < regions.size(); ++i) {
        if (i % 64 == 0)
            cancellation(cancel);
        for (unsigned j = i + 1; j < regions.size(); ++j) {
            bool contact = true;
            for (int axis = 0; axis < 3; ++axis)
                contact &= hi[i][axis] + .015 >= lo[j][axis] && hi[j][axis] + .015 >= lo[i][axis];
            if (contact) {
                graph[i].insert(j);
                graph[j].insert(i);
            }
        }
    }
    std::vector<int> colors(regions.size(), -1);
    using Entry = std::tuple<int, int, unsigned>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> heap;
    for (unsigned i = 0; i < regions.size(); ++i)
        heap.emplace(0, -int(graph[i].size()), i);
    while (!heap.empty()) {
        auto [neg_sat, degree, i] = heap.top();
        heap.pop();
        if (colors[i] >= 0 || -neg_sat != saturation[i].size())
            continue;
        auto k = keys[i];
        auto pref = ((k[0] * 13 + k[1] * 7 + k[2] * 19 + k[3] * 3) % 6 + 6) % 6;
        unsigned selected = 12;
        for (int j = 0; j < 12; ++j) {
            auto c = unsigned((pref + j) % 12);
            if (!saturation[i].contains(c)) {
                selected = c;
                break;
            }
        }
        while (saturation[i].contains(selected))
            ++selected;
        colors[i] = int(selected);
        for (auto other : graph[i])
            if (colors[other] < 0) {
                saturation[other].insert(selected);
                heap.emplace(-int(saturation[other].size()), -int(graph[other].size()), other);
            }
    }
    require(geometry.triangle_faces.size() * 3 == geometry.triangles.size(), "Triangle ownership mismatch");
    out.triangles.reserve(geometry.triangles.size());
    for (size_t i = 0; i < geometry.triangle_faces.size(); ++i) {
        auto face = geometry.triangle_faces[i];
        require(face < face_regions.size(), "Triangle face index out of bounds");
        auto a = geometry.triangles[i * 3], b = geometry.triangles[i * 3 + 1],
             c = geometry.triangles[i * 3 + 2];
        Point u{b.x - a.x, b.y - a.y, b.z - a.z}, v{c.x - a.x, c.y - a.y, c.z - a.z};
        Point n{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
        auto length = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
        float light =
            length > 1e-6f ? .72f + .28f * std::abs((n.x * .25f + n.y * .9f + n.z * .35f) / length) : 1;
        auto col = color(colors[face_regions[face]], light);
        out.triangles.push_back({a, col});
        out.triangles.push_back({b, col});
        out.triangles.push_back({c, col});
    }
    for (auto &[key, entries] : edges) {
        bool boundary = entries.size() == 1;
        auto first = face_regions[entries[0].face];
        for (auto e : entries)
            boundary |= face_regions[e.face] != first;
        if (!boundary)
            continue;
        // Only one line per geometric edge. Side walls are visual extrusion, not collision data.
        auto e = entries[0];
        auto &face = geometry.faces[e.face];
        auto a = face.points[e.a], b = face.points[e.b];
        auto col = color(colors[first], 1.18f);
        out.lines.push_back({a, col});
        out.lines.push_back({b, col});
        if (entries.size() == 1) {
            auto c = b, d = a;
            c.y -= 2;
            d.y -= 2;
            auto shade = color(colors[first], .56f);
            for (auto p : {a, b, c, a, c, d})
                out.sides.push_back({p, shade});
        }
    }
    return out;
}
} // namespace endfield_map::assets
