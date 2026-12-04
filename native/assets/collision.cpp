#include "collision.hpp"
#include "win32_raii.hpp"
#include <cmath>
#include <fstream>
#include <cctype>
namespace endfield_map::assets {
namespace {
struct Flat {
    View bytes;
    template <class T> T at(size_t p) const {
        return Cursor(slice(bytes, p, sizeof(T))).get<T>();
    }
    size_t ref(size_t p) const {
        auto q = p + at<unsigned>(p);
        require(q < bytes.size(), "Invalid collision reference");
        return q;
    }
    std::vector<size_t> table(size_t p) const {
        const auto v = std::int64_t(p) - at<std::int32_t>(p);
        require(v >= 0 && size_t(v) < bytes.size(), "Invalid collision table");
        auto n = at<std::uint16_t>(size_t(v));
        require(n >= 4 && n % 2 == 0 && n < 1024, "Invalid collision field count");
        std::vector<size_t> result;
        for (size_t k = 4; k < n; k += 2) {
            auto offset = at<std::uint16_t>(size_t(v) + k);
            result.push_back(offset ? p + offset : 0);
        }
        return result;
    }
    std::vector<size_t> vector(size_t p) const {
        p = ref(p);
        auto n = checked_size(at<unsigned>(p), 1000000);
        std::vector<size_t> result;
        result.reserve(n);
        for (size_t k = 0; k < n; ++k)
            result.push_back(ref(p + 4 + 4 * k));
        return result;
    }
    View blob(size_t p) const {
        auto a = table(p), b = table(ref(a.at(0)));
        auto q = ref(b.at(0));
        return slice(bytes, q + 4, at<unsigned>(q));
    }
};
using Matrix = std::array<std::array<float, 3>, 3>;
Matrix rotation(Cursor &r) {
    auto x = r.get<float>(), y = r.get<float>(), z = r.get<float>(), w = r.get<float>();
    require(std::abs(x * x + y * y + z * z + w * w - 1) < .001f, "Invalid collision rotation");
    return {{{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
             {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
             {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)}}};
}
Point point(Cursor &r) {
    return {r.get<float>(), r.get<float>(), r.get<float>()};
}
bool valid(Point p) {
    return std::abs(p.x) < 1e6f && std::abs(p.y) < 1e6f && std::abs(p.z) < 1e6f;
}
void count(Json &j, const char *key, size_t n = 1) {
    j[key] = j.value(key, size_t{}) + n;
}
} // namespace
Point collision_transform(const ColliderShape &s, Point p) {
    auto &m = s.matrix;
    Point q{s.position.x + m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z,
            s.position.y + m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z,
            s.position.z + m[2][0] * p.x + m[2][1] * p.y + m[2][2] * p.z};
    require(valid(q), "Invalid collision coordinate");
    return q;
}
std::vector<ColliderShape> collision_shapes(View init, View streaming, std::uint32_t version, Json &counts) {
    Flat f{init}, g{streaming};
    auto a = f.vector(f.table(f.at<unsigned>(0)).at(5));
    auto b = g.vector(g.table(g.at<unsigned>(0)).at(5));
    require(a.size() == b.size(), "Collision chunk pair mismatch");
    std::vector<ColliderShape> result;
    for (size_t i = 0; i < a.size(); ++i) {
        auto row = g.table(b[i]);
        if (row.size() < 4 || !row[3] || !row[1] || g.at<std::uint8_t>(row[1]) != 5)
            continue;
        try {
            auto props = g.table(g.ref(row[3]));
            auto keys = g.ref(props.at(3));
            auto values = g.vector(props.at(5));
            require(g.at<unsigned>(keys) == values.size(), "Collision property mismatch");
            std::map<unsigned, size_t> property;
            for (size_t k = 0; k < values.size(); ++k)
                property.emplace(g.at<unsigned>(keys + 4 + 4 * k), values[k]);
            if (!property.contains(0x9000000))
                continue;
            count(counts, "bodies");
            auto raw = g.blob(property.at(0x9000000));
            Cursor r(raw);
            auto origin = point(r);
            auto root = rotation(r);
            std::array<unsigned, 9> h{};
            for (auto &v : h)
                v = r.get<unsigned>();
            size_t boxes = h[4], rounds = h[5], other = h[6], meshes = h[7], convex = h[8], prefix = h[3];
            require(raw.size() ==
                        64 + 28 * prefix + 56 * boxes + 52 * rounds + 48 * other + 60 * (meshes + convex),
                    "Unknown collision layout");
            count(counts, "omitted_round_shapes", rounds + other);
            count(counts, "omitted_convex_shapes", convex);
            for (size_t k = 0; k < boxes + meshes; ++k) {
                bool box = k < boxes;
                size_t index = box ? k : k - boxes;
                r.seek(box ? 64 + 28 * prefix + 56 * index
                           : raw.size() - 60 * (meshes + convex) + 60 * index);
                auto local = point(r);
                auto rot = rotation(r);
                auto flags = r.get<unsigned>();
                r.skip(4);
                auto layer = r.get<unsigned>();
                if (!box)
                    r.skip(4);
                auto scale = point(r);
                r.skip(4);
                constexpr unsigned modifiers = 0x2 | 0x4 | 0x8 | 0x100 | 0x200 | 0x800 | 0x1000 | 0x8000 |
                                               0x10000 | 0x20000 | 0x40000 | 0x80000;
                if ((layer & 3) != 1 || (flags && !(box && version == 29286495 && !(flags & ~modifiers)))) {
                    count(counts, "excluded_options_or_trigger");
                    continue;
                }
                require(valid(origin) && valid(local) && scale.x > 0 && scale.y > 0 && scale.z > 0 &&
                            scale.x < 2000 && scale.y < 2000 && scale.z < 2000,
                        "Invalid collision pose");
                ColliderShape shape;
                shape.box = box;
                shape.matrix = root;
                shape.position = origin;
                shape.position = collision_transform(shape, local);
                std::array<float, 3> s{scale.x, scale.y, scale.z};
                for (int x = 0; x < 3; ++x)
                    for (int y = 0; y < 3; ++y) {
                        shape.matrix[x][y] = 0;
                        for (int z = 0; z < 3; ++z)
                            shape.matrix[x][y] += root[x][z] * rot[z][y] * s[y];
                    }
                if (!box) {
                    auto it = property.find(0x9010000 + unsigned(index));
                    if (it == property.end()) {
                        count(counts, "missing_mesh_reference");
                        continue;
                    }
                    shape.mesh = g.at<std::uint64_t>(it->second);
                    require(shape.mesh != 0, "Null collision mesh reference");
                }
                result.push_back(shape);
            }
        } catch (const std::exception &) {
            count(counts, "unsupported_bodies");
        }
    }
    return result;
}
std::map<std::uint64_t, std::string> collision_paths(View bytes, const std::set<std::uint64_t> &wanted) {
    Cursor r(bytes);
    auto strings = r.get<unsigned>(), buckets = r.get<unsigned>();
    r.skip(checked_size(buckets, 4000000) * 8);
    require(strings >= r.pos && (strings - r.pos) % 16 == 0 && strings < bytes.size(),
            "Invalid collision path table");
    std::map<std::uint64_t, std::string> result;
    while (r.pos < strings) {
        auto key = r.get<std::uint64_t>(), offset = r.get<std::uint64_t>();
        if (!wanted.contains(key))
            continue;
        require(offset < bytes.size() - strings, "Invalid collision string offset");
        Cursor value(bytes);
        value.seek(strings + size_t(offset));
        auto n = checked_size(value.get<unsigned>(), 32768);
        auto name = utf16(value.take(n));
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return char(std::tolower(c)); });
        result.emplace(key, std::move(name));
    }
    return result;
}
std::vector<Point> collision_mesh(const BundleFiles &bundle, const std::string &name) {
    std::vector<Point> result;
    constexpr std::array<std::uint8_t, 8> magic{'N', 'X', 'S', 1, 'M', 'E', 'S', 'H'};
    for (const auto &[file, bytes] : bundle) {
        if (file.ends_with(".resS") || file.ends_with(".resource"))
            continue;
        SerializedFile asset(bytes);
        for (const auto &o : asset.objects) {
            if (asset.class_id(o) != 43)
                continue;
            auto raw = slice(bytes, o.offset, o.size);
            Cursor r(raw);
            auto label = r.string32();
            std::transform(label.begin(), label.end(), label.begin(),
                           [](unsigned char c) { return char(std::tolower(c)); });
            if (label != name)
                continue;
            require(result.empty(), "Ambiguous collision mesh");
            auto it = std::search(raw.begin(), raw.end(), magic.begin(), magic.end());
            require(it != raw.end(), "Unsupported convex or uncooked mesh");
            r.seek(size_t(it - raw.begin()) + 8);
            require(r.get<unsigned>() == 15 && r.get<unsigned>() == 1, "Unsupported collision mesh version");
            auto type = r.get<unsigned>();
            auto n = checked_size(r.get<unsigned>(), 4000000), t = checked_size(r.get<unsigned>(), 6000000);
            require((type == 6 || type == 10) && n > 0 && t > 0, "Unsupported collision indices");
            std::vector<Point> vertices;
            vertices.reserve(n);
            for (size_t k = 0; k < n; ++k) {
                auto p = point(r);
                require(valid(p), "Invalid collision vertex");
                vertices.push_back(p);
            }
            result.reserve(t * 3);
            for (size_t k = 0; k < t * 3; ++k) {
                auto j = type == 6 ? r.get<std::uint8_t>() : r.get<std::uint16_t>();
                require(j < n, "Collision index out of bounds");
                result.push_back(vertices[j]);
            }
        }
    }
    require(!result.empty(), "Missing cooked collision mesh");
    return result;
}
std::vector<Point> collision_box() {
    std::array<Point, 8> p;
    size_t i = 0;
    for (float x : {-1.f, 1.f})
        for (float y : {-1.f, 1.f})
            for (float z : {-1.f, 1.f})
                p[i++] = {x, y, z};
    constexpr unsigned indices[]{0, 1, 3, 0, 3, 2, 4, 6, 7, 4, 7, 5, 0, 4, 5, 0, 5, 1,
                                 2, 3, 7, 2, 7, 6, 0, 2, 6, 0, 6, 4, 1, 5, 7, 1, 7, 3};
    std::vector<Point> result;
    for (auto j : indices)
        result.push_back(p[j]);
    return result;
}
std::vector<CollisionWall> collision_walls(View bytes) {
    Cursor r(bytes);
    require(r.get<std::uint8_t>() == 43, "Unknown level wall layout");
    const auto groups = r.get<std::int32_t>();
    if (groups == -1)
        return {};
    require(groups >= 0 && groups <= 65536, "Invalid wall group count");
    auto bounds = [&] {
        require(r.get<std::uint8_t>() == 2, "Unknown wall bounds");
        auto c = point(r), s = point(r);
        require(valid(c) && valid(s) && s.x >= 0 && s.y >= 0 && s.z >= 0, "Invalid wall bounds");
    };
    std::vector<CollisionWall> result;
    for (int g = 0; g < groups; ++g) {
        require(r.get<std::uint8_t>() == 8, "Unknown wall group");
        bounds();
        auto check = r.get<std::uint8_t>();
        bool conditional = check != 255;
        if (check != 255) {
            require(check == 2, "Unknown wall condition");
            auto kind = r.get<int>();
            require(kind >= 0 && kind <= 1, "Unknown wall condition type");
            auto mission = r.get<std::uint8_t>();
            if (mission != 255) {
                require(mission == 4, "Unknown mission wall condition");
                auto reasons = [&] {
                    auto n = r.get<int>();
                    require(n >= -1 && n <= 4096, "Invalid wall mission list");
                    for (int i = 0; i < n; ++i) {
                        require(r.get<std::uint8_t>() == 4, "Unknown wall mission reason");
                        r.skip(8); // detailState and indexed mission ID, never interpreted as completed
                        require(r.get<std::uint8_t>() <= 1 && r.get<std::uint8_t>() <= 1,
                                "Invalid wall mission flags");
                    }
                };
                reasons();
                require(r.get<std::uint8_t>() <= 1 && r.get<std::uint8_t>() <= 1,
                        "Invalid wall mission combination");
                reasons();
            }
        }
        auto active = r.get<std::uint8_t>();
        require(active <= 1, "Invalid wall state");
        r.skip(8);
        auto count = checked_size(r.get<unsigned>(), 65536);
        std::vector<CollisionWall> pieces;
        for (size_t p = 0; p < count; ++p) {
            require(r.get<std::uint8_t>() == 10, "Unknown wall polyline");
            bounds();
            auto no_effect = r.get<std::uint8_t>(), obstacle = r.get<std::uint8_t>();
            require(no_effect <= 1 && obstacle <= 1, "Invalid wall flags");
            auto low = r.get<float>(), high = r.get<float>();
            require(std::isfinite(low) && std::isfinite(high) && low <= high, "Invalid wall heights");
            r.skip(4); // optional indexed visual-effect name
            auto n = checked_size(r.get<unsigned>(), 65536);
            require(n >= 2, "Empty wall polyline");
            std::vector<std::array<float, 2>> points;
            for (size_t i = 0; i < n; ++i) {
                auto x = r.get<float>(), z = r.get<float>();
                require(valid({x, low, z}), "Invalid wall point");
                points.push_back({x, z});
            }
            auto push = r.get<float>(), warning = r.get<float>();
            auto usage = r.get<int>();
            require(std::isfinite(push) && std::isfinite(warning) && usage >= 0 && usage < 8,
                    "Unknown wall usage");
            auto visual_low = r.get<float>(), visual_high = r.get<float>();
            require(std::isfinite(visual_low) && std::isfinite(visual_high), "Invalid wall visual height");
            for (size_t i = 1; i < n; ++i)
                pieces.push_back(
                    {points[i - 1][0], points[i - 1][1], points[i][0], points[i][1], low, high, 0,
                     unsigned(active) | ((conditional || usage == 2 || usage == 3 || usage == 4) ? 2u : 0u)});
        }
        r.skip(4);
        auto script = r.get<std::uint64_t>();
        auto slot = r.get<std::uint32_t>();
        for (auto &w : pieces) {
            w.id = slot;
            if (script)
                w.flags |= 2;
            result.push_back(w);
        }
        require(result.size() <= 65536, "Too many wall segments");
    }
    return result;
}
void write_collision_cache(const std::filesystem::path &file, std::string_view scene, std::uint32_t version,
                           const std::vector<Point> &tri, const std::vector<CollisionWall> &walls) {
    require(!tri.empty() && tri.size() % 3 == 0 && tri.size() / 3 <= 32000000 && scene.size() < 64,
            "Collision cache limits exceeded");
    Point lo = tri[0], hi = lo;
    for (auto p : tri) {
        require(valid(p), "Invalid cache vertex");
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    Point center{(lo.x + hi.x) / 2, (lo.y + hi.y) / 2, (lo.z + hi.z) / 2};
    float radius = std::max(1.f, std::hypot(hi.x - lo.x, hi.z - lo.z) / 2),
          height = std::max(1.f, (hi.y - lo.y) / 2);
    require(radius <= 2000 && height <= 2000, "Collision scene extent exceeds format");
    struct Header {
        char magic[8], scene[64];
        std::uint32_t version;
        Point center;
        float radius, height;
        std::uint32_t boxes, triangles;
    } h{};
    static_assert(sizeof(h) == 104);
    std::memcpy(h.magic, "EFWALK04", 8);
    std::memcpy(h.scene, scene.data(), scene.size());
    h.version = version;
    h.center = center;
    h.radius = radius;
    h.height = height;
    std::filesystem::create_directories(file.parent_path());
    auto temp = file;
    temp += L".tmp";
    try {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        auto write = [&](const auto &v) { out.write(reinterpret_cast<const char *>(&v), sizeof(v)); };
        write(h);
        write(std::uint32_t{}); // no fabricated support or mushroom surfaces
        static_assert(sizeof(CollisionWall) == 32);
        require(walls.size() <= 65536, "Wall cache limits exceeded");
        write(std::uint32_t(walls.size()));
        out.write(reinterpret_cast<const char *>(walls.data()),
                  std::streamsize(walls.size() * sizeof(CollisionWall)));
        write(center);
        write(radius);
        write(height);
        write(std::uint32_t(tri.size() / 3));
        out.write(reinterpret_cast<const char *>(tri.data()), std::streamsize(tri.size() * sizeof(Point)));
        out.close();
        require(bool(out), "Cannot write collision cache");
        require(MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) !=
                    0,
                "Cannot publish collision cache");
    } catch (...) {
        std::error_code ec;
        std::filesystem::remove(temp, ec);
        throw;
    }
}
bool collision_cache_matches(const std::filesystem::path &path, std::string_view scene,
                             std::uint32_t version) {
    try {
        std::ifstream file(path, std::ios::binary);
        std::array<std::uint8_t, 104> raw{};
        if (!file.read(reinterpret_cast<char *>(raw.data()), raw.size()))
            return false;
        Cursor r(raw);
        auto magic = r.text(8);
        auto name = r.take(64);
        if ((magic != "EFWALK01" && magic != "EFWALK02" && magic != "EFWALK03" && magic != "EFWALK04") ||
            name[63] || std::string_view(reinterpret_cast<const char *>(name.data())) != scene ||
            r.get<unsigned>() != version)
            return false;
        r.skip(20);
        auto boxes = r.get<unsigned>(), triangles = r.get<unsigned>();
        if (boxes > 8192 || triangles > 400000 || (!triangles && magic != "EFWALK04"))
            return false;
        const auto size = std::filesystem::file_size(path);
        std::uint64_t end = 104 + std::uint64_t(boxes) * 24 + std::uint64_t(triangles) * 36;
        auto section = [&](unsigned maximum, unsigned stride, unsigned minimum = 0) {
            if (end + 4 > size)
                return false;
            file.seekg(std::streamoff(end));
            std::uint32_t n{};
            if (!file.read(reinterpret_cast<char *>(&n), 4) || n > maximum || n < minimum)
                return false;
            end += 4 + std::uint64_t(n) * stride;
            return end <= size;
        };
        if (end > size || (magic != "EFWALK01" && !section(8192, 12)))
            return false;
        if ((magic == "EFWALK03" || magic == "EFWALK04") && !section(65536, 32))
            return false;
        if (magic == "EFWALK04") {
            if (end + 24 > size)
                return false;
            end += 20;
            if (!section(32000000, 36, 1))
                return false;
        }
        return end == size;
    } catch (const std::exception &) {
        return false;
    }
}
} // namespace endfield_map::assets
