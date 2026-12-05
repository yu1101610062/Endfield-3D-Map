#include "effects.hpp"
#include "effect_states.hpp"
#include "operations.hpp"
#include "mechanisms/authoring.hpp"
#include "bridges.hpp"
#include "collision.hpp"
#include "supports.hpp"
#include <charconv>
#include <cmath>
#include <numbers>

namespace endfield_map::assets {
namespace {
using Id = std::uint64_t;
Id identifier(const Json &j) {
    if (j.is_number_unsigned())
        return j.get<Id>();
    if (j.is_number_integer()) {
        auto n = j.get<std::int64_t>();
        return n > 0 ? Id(n) : 0;
    }
    if (!j.is_string())
        return 0;
    auto s = j.get<std::string>();
    Id id = 0;
    auto r = std::from_chars(s.data(), s.data() + s.size(), id);
    return r.ec == std::errc{} && r.ptr == s.data() + s.size() ? id : 0;
}
Json xyz(Point p) {
    return Json::array({p.x, p.y, p.z});
}
Point point(const Json &j) {
    return {j.at(0), j.at(1), j.at(2)};
}
struct EffectNames {
    const std::map<std::string, FileEntry> &files;
    std::map<unsigned, Bytes> pages;
    std::string operator()(unsigned index) {
        if (index >= 0xfffffffeu)
            return {};
        constexpr unsigned page_size = 4000;
        auto [it, fresh] = pages.try_emplace(index / page_size);
        if (fresh) {
            auto bytes =
                files.at("Data/Json/StringPool/StringPool" + std::to_string(index / page_size) + ".byte")
                    .read();
            Cursor r(bytes);
            if (index / page_size == 0)
                r.skip(4);
            require(r.text(4) == "USPC" && r.get<unsigned>() == 1 && r.get<unsigned>() == 1,
                    "Unsupported effect string pool");
            auto count = r.get<unsigned>(), size = r.get<unsigned>(), compressed = r.get<unsigned>();
            require(count <= page_size && size <= 4 * 1024 * 1024, "Effect string pool budget exceeded");
            it->second = lz4_decode(r.take(compressed), size);
            require(Cursor(it->second).get<unsigned>() == count, "Invalid effect string pool count");
        }
        Cursor r(it->second);
        auto count = r.get<unsigned>(), slot = index % page_size;
        require(slot < count, "Effect string index outside page");
        r.skip(slot * 4);
        auto offset = r.get<unsigned>();
        r.seek(4 + 4 * size_t(count) + offset);
        return r.text(checked_size(r.get<unsigned>(), 32768));
    }
};
struct Flat {
    View b;
    template <class T> T at(size_t p) const {
        return Cursor(slice(b, p, sizeof(T))).get<T>();
    }
    size_t ref(size_t p) const {
        require(p != 0, "Missing effect reference");
        auto n = at<unsigned>(p);
        require(n < b.size() && p < b.size() - n, "Invalid effect reference");
        return p + n;
    }
    std::vector<size_t> table(size_t p) const {
        auto v = std::int64_t(p) - at<std::int32_t>(p);
        require(v >= 0 && size_t(v) < b.size(), "Invalid effect table");
        auto n = at<std::uint16_t>(size_t(v));
        require(n >= 4 && !(n % 2) && n < 1024, "Invalid effect fields");
        std::vector<size_t> out;
        for (unsigned i = 4; i < n; i += 2) {
            auto x = at<std::uint16_t>(size_t(v) + i);
            out.push_back(x ? p + x : 0);
        }
        return out;
    }
    std::vector<size_t> vector(size_t p) const {
        p = ref(p);
        auto n = checked_size(at<unsigned>(p), 1000000);
        slice(b, p + 4, n * 4);
        std::vector<size_t> out;
        for (size_t i = 0; i < n; ++i)
            out.push_back(ref(p + 4 + 4 * i));
        return out;
    }
    std::string string(size_t p) const {
        p = ref(p);
        auto n = checked_size(at<unsigned>(p), 32768);
        auto v = slice(b, p + 4, n);
        return {reinterpret_cast<const char *>(v.data()), v.size()};
    }
};
struct Index {
    bool invalid;
    unsigned type, grid, index;
};
struct Group {
    Index first;
    unsigned count, total;
};
Index index(const Flat &f, size_t p) {
    return {f.at<std::uint8_t>(p) != 0, f.at<unsigned>(p + 4), f.at<unsigned>(p + 8), f.at<unsigned>(p + 12)};
}
Group group(const Flat &f, size_t p) {
    return {index(f, p), f.at<unsigned>(p + 16), f.at<unsigned>(p + 20)};
}
Json raw(Index i) {
    return {{"invalid", i.invalid}, {"type", i.type}, {"grid", i.grid}, {"index", i.index}};
}
Json raw(Group g) {
    auto j = raw(g.first);
    j["count"] = g.count;
    j["total"] = g.total;
    return j;
}
struct Grid {
    Flat f;
    std::vector<size_t> fields;
    std::string file;
    std::vector<std::string> strings;
    std::pair<size_t, size_t> array(unsigned field, size_t stride) const {
        if (field >= fields.size() || !fields[field])
            return {};
        auto p = f.ref(fields[field]);
        auto n = checked_size(f.at<unsigned>(p), 1000000);
        slice(f.b, p + 4, n * stride);
        return {p + 4, n};
    }
    size_t element(unsigned field, size_t stride, unsigned i) const {
        auto [p, n] = array(field, stride);
        require(i < n, "Effect index outside grid");
        return p + i * stride;
    }
};
Point point(const Flat &f, size_t p) {
    Point v{f.at<float>(p), f.at<float>(p + 4), f.at<float>(p + 8)};
    require(std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::abs(v.x) < 1e6 &&
                std::abs(v.y) < 1e6 && std::abs(v.z) < 1e6,
            "Invalid effect transform");
    return v;
}
void increment(Json &j, const char *key, size_t n = 1) {
    j[key] = j.value(key, size_t{}) + n;
}
Id recipe_id(std::string_view scene, Id source, Id entity, unsigned variant) {
    auto h = support_id(scene, "effect", unsigned(source), variant);
    h ^= (source >> 32) * 1099511628211ULL;
    h ^= entity * 1099511628211ULL;
    return 0xe600000000000000ULL | (h & 0x00ffffffffffffffULL);
}
Json navigation_hierarchy(const BundleFiles &prefab) {
    Json result = Json::array();
    using LocalId = std::int64_t;
    for (const auto &[file_name, bytes] : prefab) {
        if (file_name.ends_with(".resS") || file_name.ends_with(".resource"))
            continue;
        SerializedFile file(bytes);
        std::map<LocalId, Json> objects, transforms;
        std::map<LocalId, LocalId> transform_by_object;
        std::vector<std::pair<LocalId, Json>> navigation;
        auto local = [](const Json &reference) {
            require(reference.at("m_FileID").get<int>() == 0, "External effect hierarchy reference");
            return reference.at("m_PathID").get<LocalId>();
        };
        for (const auto &o : file.objects) {
            auto type = file.class_id(o);
            if (type != 1 && type != 4 && type != 114)
                continue;
            auto tree = file.read(o);
            if (type == 1)
                objects.emplace(o.id, std::move(tree));
            else if (type == 4) {
                transform_by_object.emplace(local(tree.at("m_GameObject")), o.id);
                transforms.emplace(o.id, std::move(tree));
            } else if (tree.contains("navmeshDataPath"))
                navigation.emplace_back(o.id, std::move(tree));
        }
        for (const auto &[id, data] : navigation) {
            std::vector<std::string> names;
            Json chain = Json::array();
            std::set<LocalId> visited;
            for (auto tid = transform_by_object.at(local(data.at("m_GameObject"))); tid;) {
                require(visited.size() < 128 && visited.insert(tid).second, "Cyclic effect hierarchy");
                const auto &t = transforms.at(tid), &o = objects.at(local(t.at("m_GameObject")));
                chain.push_back({{"name", o.at("m_Name")},
                                 {"active", o.at("m_IsActive")},
                                 {"position", t.at("m_LocalPosition")},
                                 {"rotation", t.at("m_LocalRotation")},
                                 {"scale", t.at("m_LocalScale")}});
                auto parent = local(t.at("m_Father"));
                if (parent)
                    names.push_back(o.at("m_Name").get<std::string>());
                tid = parent;
            }
            std::reverse(names.begin(), names.end());
            std::string path;
            for (const auto &name : names) {
                if (!path.empty())
                    path += '/';
                path += name;
            }
            result.push_back({{"file", file_name},
                              {"component", id},
                              {"object_path", path},
                              {"transform_chain", chain},
                              {"navigation_path", data.at("navmeshDataPath")},
                              {"enabled", data.at("m_Enabled")}});
        }
    }
    return result;
}
bool future_surface(const Json &hierarchy, const Json &projection, Json &witness,
                    bool require_activation = true) {
    if (!projection.value("verified", false) || hierarchy.size() != 1)
        return false;
    const auto &surface = hierarchy.at(0);
    const auto path = surface.at("object_path").get<std::string>();
    if (path.empty())
        return false;
    for (const auto &shape : projection.at("shapes")) {
        bool live = true, directly_activated = false;
        std::vector<std::string> ancestors;
        std::string prefix;
        size_t begin = 0;
        while (begin <= path.size()) {
            auto end = path.find('/', begin);
            if (end == std::string::npos)
                end = path.size();
            if (!prefix.empty())
                prefix += '/';
            prefix += path.substr(begin, end - begin);
            ancestors.push_back(prefix);
            if (end == path.size())
                break;
            begin = end + 1;
        }
        // The blueprint nav pose is usable only if every future ancestor stays
        // active. All movement/animation behavior was rejected by the solver.
        for (const auto &[node, active] : shape.at("active_nodes").items()) {
            if (!active.is_boolean()) {
                live = false;
                break;
            }
            if (std::find(ancestors.begin(), ancestors.end(), node) != ancestors.end()) {
                live &= active.get<bool>();
                directly_activated |= active.get<bool>();
            }
        }
        // Nodes untouched by the proven entry sequence retain their authored
        // default. Node names are exact paths, never spatial-nearest matches.
        const auto &chain = surface.at("transform_chain");
        for (size_t i = 0; i < chain.size(); ++i) {
            const auto &node = chain.at(i);
            const auto active = node.at("active").is_boolean() ? node.at("active").get<bool>()
                                                               : node.at("active").get<int>() != 0;
            if (active)
                continue;
            if (i >= ancestors.size()) {
                live = false;
                break;
            }
            const auto &node_path = ancestors[ancestors.size() - 1 - i];
            if (!shape.at("active_nodes").value(node_path, false)) {
                live = false;
                break;
            }
        }
        // MovableSurface behaves like SetActive on the named GameObject,
        // followed by a transform refresh on its own navigation component.
        // It never changes that component's enabled property.
        if (require_activation) {
            const bool component_active = !surface.contains("enabled") ||
                (surface.at("enabled").is_boolean() ? surface.at("enabled").get<bool>()
                                                   : surface.at("enabled").get<int>() != 0);
            live &= component_active;
        }
        if (live && (directly_activated || !require_activation)) {
            witness = {
                {"shape", shape},
                {"navigation_object_path", path},
                {"scope", "authored-navigation-surface"},
                {"method",
                 "future state activates the exact prefab navigation hierarchy with unchanged transforms"}};
            return true;
        }
    }
    return false;
}
void bounds(Json &j, const std::vector<Point> &points) {
    if (points.empty())
        return;
    auto lo = points.front(), hi = lo;
    for (auto p : points) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    j["bounds"] = {xyz(lo), xyz(hi)};
}
} // namespace

bool effect_surface_ready(const Json &hierarchy, const Json &projection, Json &witness) {
    return future_surface(hierarchy, projection, witness);
}

namespace {
using EffectMatrix = std::array<std::array<double, 4>, 4>;
EffectMatrix effect_identity() {
    EffectMatrix m{};
    for (unsigned i = 0; i < 4; ++i)
        m[i][i] = 1;
    return m;
}
EffectMatrix effect_multiply(const EffectMatrix &a, const EffectMatrix &b) {
    EffectMatrix m{};
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = 0; j < 4; ++j)
            for (unsigned k = 0; k < 4; ++k)
                m[i][j] += a[i][k] * b[k][j];
    return m;
}
Point object_point(const Json &j) {
    Point p{j.at("x"), j.at("y"), j.at("z")};
    require(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z), "Nonfinite effect pose");
    return p;
}
EffectMatrix effect_trs(EffectMatrix m, Point p, Point scale) {
    require(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::isfinite(scale.x) &&
                std::isfinite(scale.y) && std::isfinite(scale.z) && scale.x > 0 && scale.y > 0 &&
                scale.z > 0 && scale.x <= 100 && scale.y <= 100 && scale.z <= 100,
            "Unsupported effect TRS");
    const std::array<double, 3> s{scale.x, scale.y, scale.z}, v{p.x, p.y, p.z};
    for (unsigned i = 0; i < 3; ++i) {
        for (unsigned j = 0; j < 3; ++j)
            m[i][j] *= s[j];
        m[i][3] = v[i];
    }
    return m;
}
EffectMatrix effect_quaternion(const Json &q) {
    double x = q.at("x"), y = q.at("y"), z = q.at("z"), w = q.at("w"), n = x * x + y * y + z * z + w * w;
    require(std::isfinite(n) && n > 1e-12, "Invalid effect quaternion");
    auto m = effect_identity();
    m[0][0] = 1 - 2 * (y * y + z * z) / n;
    m[0][1] = 2 * (x * y - z * w) / n;
    m[0][2] = 2 * (x * z + y * w) / n;
    m[1][0] = 2 * (x * y + z * w) / n;
    m[1][1] = 1 - 2 * (x * x + z * z) / n;
    m[1][2] = 2 * (y * z - x * w) / n;
    m[2][0] = 2 * (x * z - y * w) / n;
    m[2][1] = 2 * (y * z + x * w) / n;
    m[2][2] = 1 - 2 * (x * x + y * y) / n;
    return m;
}
EffectMatrix effect_euler(Point p) {
    require(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z), "Invalid effect Euler pose");
    const double x = p.x * std::numbers::pi / 180, y = p.y * std::numbers::pi / 180,
                 z = p.z * std::numbers::pi / 180;
    auto a = effect_identity(), b = a, c = a;
    a[1][1] = a[2][2] = std::cos(x);
    a[1][2] = -std::sin(x);
    a[2][1] = std::sin(x);
    b[0][0] = b[2][2] = std::cos(y);
    b[0][2] = std::sin(y);
    b[2][0] = -std::sin(y);
    c[0][0] = c[1][1] = std::cos(z);
    c[0][1] = -std::sin(z);
    c[1][0] = std::sin(z);
    return effect_multiply(b, effect_multiply(a, c));
}
bool flag(const Json &j) {
    return j.is_boolean() ? j.get<bool>() : j.get<int>() != 0;
}
} // namespace
std::vector<Point> effect_transform_collision(const std::vector<Point> &local, const Json &chain,
                                              Point position, Point rotation, Point scale) {
    require(local.size() % 3 == 0 && local.size() * sizeof(Point) <= support_byte_budget &&
                chain.is_array() && chain.size() <= 128,
            "Invalid effect collision transform input");
    auto hierarchy = effect_identity();
    for (const auto &t : chain)
        hierarchy = effect_multiply(effect_trs(effect_quaternion(t.at("rotation")),
                                               object_point(t.at("position")), object_point(t.at("scale"))),
                                    hierarchy);
    auto world = effect_multiply(effect_trs(effect_euler(rotation), position, scale), hierarchy);
    std::vector<Point> out;
    out.reserve(local.size());
    for (auto p : local) {
        require(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z),
                "Invalid cooked effect vertex");
        const std::array<double, 4> v{p.x, p.y, p.z, 1};
        std::array<float, 3> r{};
        for (unsigned i = 0; i < 3; ++i) {
            double n = 0;
            for (unsigned k = 0; k < 4; ++k)
                n += world[i][k] * v[k];
            require(std::isfinite(n) && std::abs(n) < 1e6, "Effect collision transform overflow");
            r[i] = float(n);
        }
        out.push_back({r[0], r[1], r[2]});
    }
    return out;
}
std::vector<EffectCollider> effect_mesh_colliders(const BundleFiles &prefab, Point position, Point rotation,
                                                  Point scale, const Cancel &cancel) {
    using LocalId = std::int64_t;
    std::vector<EffectCollider> result;
    for (const auto &[name, bytes] : prefab) {
        cancellation(cancel);
        if (name.ends_with(".resS") || name.ends_with(".resource"))
            continue;
        SerializedFile file(bytes);
        std::map<LocalId, Json> objects, transforms;
        std::map<LocalId, LocalId> by_object;
        std::map<LocalId, std::string> meshes;
        std::vector<std::pair<int, std::pair<LocalId, Json>>> colliders;
        auto reference = [](const Json &r) {
            require(r.at("m_FileID").get<int>() == 0, "External effect collider reference is unresolved");
            return r.at("m_PathID").get<LocalId>();
        };
        for (const auto &o : file.objects) {
            auto type = file.class_id(o);
            if (type == 43) {
                Cursor raw(slice(bytes, o.offset, o.size));
                auto label = raw.string32();
                std::transform(label.begin(), label.end(), label.begin(),
                               [](unsigned char c) { return char(std::tolower(c)); });
                meshes.emplace(o.id, std::move(label));
                continue;
            }
            if (type != 1 && type != 4 && type != 64 && type != 65 && type != 135 && type != 136 &&
                type != 143 && type != 154)
                continue;
            auto tree = file.read(o);
            if (type == 1)
                objects.emplace(o.id, std::move(tree));
            else if (type == 4) {
                require(by_object.emplace(reference(tree.at("m_GameObject")), o.id).second,
                        "Duplicate effect collider transform");
                transforms.emplace(o.id, std::move(tree));
            } else
                colliders.push_back({type, {o.id, std::move(tree)}});
        }
        std::map<LocalId, std::vector<Point>> cooked;
        for (const auto &[type, pair] : colliders) {
            cancellation(cancel);
            const auto &[cid, c] = pair;
            EffectCollider out;
            out.evidence = {{"file", name}, {"component", cid}, {"class_id", type}, {"collider", c}};
            try {
                Json chain = Json::array();
                std::vector<std::string> names;
                std::set<LocalId> visited;
                const auto gid = reference(c.at("m_GameObject"));
                out.evidence["layer"] = objects.at(gid).at("m_Layer");
                for (auto t = by_object.at(gid); t;) {
                    require(visited.size() < 128 && visited.insert(t).second,
                            "Cyclic effect collider hierarchy");
                    const auto &tr = transforms.at(t), &go = objects.at(reference(tr.at("m_GameObject")));
                    chain.push_back({{"name", go.at("m_Name")},
                                     {"active", go.at("m_IsActive")},
                                     {"position", tr.at("m_LocalPosition")},
                                     {"rotation", tr.at("m_LocalRotation")},
                                     {"scale", tr.at("m_LocalScale")}});
                    auto parent = reference(tr.at("m_Father"));
                    if (parent)
                        names.push_back(go.at("m_Name").get<std::string>());
                    t = parent;
                }
                std::reverse(names.begin(), names.end());
                std::string path;
                for (const auto &n : names) {
                    if (!path.empty())
                        path += '/';
                    path += n;
                }
                out.hierarchy = {{"object_path", path}, {"transform_chain", chain}};
                out.blocking =
                    flag(c.value("m_Enabled", Json(true))) && !flag(c.value("m_IsTrigger", Json(false)));
                if (!out.blocking) {
                    out.decoded = true;
                    result.push_back(std::move(out));
                    continue;
                }
                require(c.value("m_ColliderOptions", 0) == 0 || c.value("m_ColliderOptions", 0) == 4,
                        "Unsupported effect collider modifiers");
                std::vector<Point> local;
                if (type == 64) {
                    require(!flag(c.at("m_Convex")), "Convex effect collider is not decoded");
                    auto mid = reference(c.at("m_Mesh"));
                    auto [it, fresh] = cooked.try_emplace(mid);
                    if (fresh)
                        it->second = collision_mesh(prefab, meshes.at(mid));
                    require(!it->second.empty(), "Effect cooked mesh failed to resolve");
                    local = it->second;
                    out.evidence["mesh_object"] = mid;
                    out.evidence["mesh_name"] = meshes.at(mid);
                    out.evidence["mesh_source"] = "PhysX cooked triangle mesh";
                } else if (type == 65) {
                    auto size = object_point(c.at("m_Size")), center = object_point(c.at("m_Center"));
                    require(size.x > 0 && size.y > 0 && size.z > 0, "Invalid effect box size");
                    local = collision_box();
                    for (auto &p : local)
                        p = {center.x + p.x * size.x * .5f, center.y + p.y * size.y * .5f,
                             center.z + p.z * size.z * .5f};
                } else
                    throw std::runtime_error("Unsupported future collider shape");
                out.collision = effect_transform_collision(local, chain, position, rotation, scale);
                out.decoded = true;
            } catch (const std::exception &e) {
                cancellation(cancel);
                out.evidence["unknown"] = e.what();
            }
            result.push_back(std::move(out));
        }
    }
    return result;
}
std::vector<EffectCollisionShape> project_effect_colliders(const std::vector<EffectCollider> &colliders,
                                                           const Json &projection, const Cancel &cancel) {
    std::vector<EffectCollisionShape> result;
    if (!projection.value("verified", false))
        return result;
    for (const auto &shape : projection.at("shapes")) {
        cancellation(cancel);
        EffectCollisionShape out;
        out.complete = true;
        Json active = Json::array(), excluded = Json::array(), unresolved = Json::array();
        Json one = {{"verified", true}, {"shapes", Json::array({shape})}};
        for (const auto &c : colliders) {
            if (!c.blocking) {
                excluded.push_back({{"reason", "disabled-or-trigger"}, {"collider", c.evidence}});
                continue;
            }
            if (c.hierarchy.empty()) {
                out.complete = false;
                unresolved.push_back(c.evidence);
                continue;
            }
            Json witness;
            if (!future_surface(Json::array({c.hierarchy}), one, witness, false)) {
                excluded.push_back({{"reason", "inactive-in-this-future-shape"}, {"collider", c.evidence}});
                continue;
            }
            if (!c.decoded) {
                out.complete = false;
                unresolved.push_back(c.evidence);
                continue;
            }
            require((out.collision.size() + c.collision.size()) * sizeof(Point) <= support_byte_budget,
                    "Future collider set exceeds budget");
            out.collision.insert(out.collision.end(), c.collision.begin(), c.collision.end());
            active.push_back(c.evidence);
        }
        if (!out.collision.empty())
            out.faces = support_faces(out.collision, cancel);
        out.evidence = {{"shape", shape},
                        {"active_colliders", active},
                        {"excluded_colliders", excluded},
                        {"unresolved_colliders", unresolved},
                        {"prefab_collision_complete", out.complete},
                        {"geometry_kind", "derived-standing-candidates"},
                        {"standing_limit_degrees", 46},
                        {"footprint_and_headroom_verified", false},
                        {"applied_to_planner_collision", false}};
        result.push_back(std::move(out));
    }
    return result;
}

Json dynamic_effect_models(const std::map<std::string, Bytes> &main_files, const std::set<Id> &wanted,
                           const Cancel &cancel) {
    std::map<unsigned, Grid> grids;
    for (const auto &[file, bytes] : main_files) {
        cancellation(cancel);
        Flat f{bytes};
        auto top = f.table(f.at<unsigned>(0));
        require(top.size() > 4 && top[0] && f.at<unsigned>(top[0]) == 100, "Unsupported effect ECS schema");
        std::vector<std::string> strings;
        if (top[4])
            for (auto at : f.vector(top[4])) {
                auto n = checked_size(f.at<unsigned>(at), 32768);
                auto s = slice(bytes, at + 4, n);
                strings.emplace_back(reinterpret_cast<const char *>(s.data()), s.size());
            }
        for (auto p : f.vector(top[3])) {
            auto fields = f.table(p);
            require(!fields.empty() && fields[0], "Missing effect grid");
            auto id = f.at<unsigned>(fields[0]);
            require(grids.emplace(id, Grid{f, std::move(fields), file, strings}).second,
                    "Duplicate effect grid");
        }
    }
    Json result = Json::object();
    for (const auto &[gid, g] : grids) {
        cancellation(cancel);
        auto [p, n] = g.array(33, 84);
        for (unsigned ri = 0; ri < n; ++ri) {
            auto root = p + 84 * ri;
            auto comps = group(g.f, root + 8);
            if (comps.first.invalid || comps.first.type != 1 || comps.count > 128)
                continue;
            auto cg = grids.find(comps.first.grid);
            if (cg == grids.end())
                continue;
            Id entity = 0;
            std::vector<Index> indexes;
            for (unsigned k = 0; k < comps.count; ++k) {
                auto x = index(cg->second.f, cg->second.element(5, 16, comps.first.index + k));
                indexes.push_back(x);
                if (!x.invalid && x.type == 15) {
                    auto &v = grids.at(x.grid);
                    entity = v.f.at<Id>(v.element(17, 16, x.index));
                }
            }
            if (!wanted.contains(entity))
                continue;
            Json record = {{"dynamic_entity", entity},
                           {"namespace", "dynamic-scene"},
                           {"main_file", g.file},
                           {"root_grid", gid},
                           {"root_index", ri},
                           {"root_type", g.f.at<unsigned>(root)},
                           {"components", Json::array()},
                           {"models", Json::array()},
                           {"predicates", Json::array()},
                           {"unknown", Json::array()}};
            for (auto x : indexes) {
                record["components"].push_back(raw(x));
                if (x.invalid)
                    continue;
                auto &v = grids.at(x.grid);
                try {
                    if (x.type == 51) {
                        auto a = v.element(52, 48, x.index);
                        Json extras = Json::array();
                        for (unsigned k = 0; k < 4; ++k)
                            extras.push_back(v.f.at<std::int32_t>(a + 24 + 4 * k));
                        record["predicates"].push_back({{"kind", "map_var"},
                                                        {"key", v.f.at<std::int32_t>(a)},
                                                        {"control_load", v.f.at<std::uint8_t>(a + 4) != 0},
                                                        {"compare_type", v.f.at<unsigned>(a + 8)},
                                                        {"value", v.f.at<std::int64_t>(a + 16)},
                                                        {"extra", extras},
                                                        {"map_id_key", v.f.at<std::int32_t>(a + 40)}});
                    } else if (x.type == 35) {
                        auto a = v.element(37, 36, x.index);
                        auto key = v.f.at<unsigned>(a);
                        record["model_state"] = {{"model_string_index", key},
                                                 {"use_old_version", v.f.at<std::uint8_t>(a + 4) != 0},
                                                 {"key_state_map", raw(group(v.f, a + 8))},
                                                 {"key_state", v.f.at<std::int32_t>(a + 32)}};
                        if (key < v.strings.size())
                            record["model_state"]["model_id"] = v.strings[key];
                    } else if (x.type == 30) {
                        auto a = v.element(32, 132, x.index);
                        auto res = group(v.f, a);
                        Json tail = Json::array();
                        for (unsigned k = 112; k < 132; k += 4)
                            tail.push_back(v.f.at<unsigned>(a + k));
                        record["resource"] = {{"groups", raw(res)},
                                              {"status_tail_raw", tail},
                                              {"skip_load_unload", v.f.at<std::uint8_t>(a + 124) != 0}};
                        if (res.first.invalid || res.first.type != 10 || res.count > 128) {
                            record["unknown"].push_back("unsupported resource group");
                            continue;
                        }
                        auto &r = grids.at(res.first.grid);
                        for (unsigned k = 0; k < res.count; ++k) {
                            auto z = r.element(12, 88, res.first.index + k);
                            auto resources = group(r.f, z);
                            Json state = {{"scene_state", r.f.at<unsigned>(z + 24)},
                                          {"logic_state", r.f.at<unsigned>(z + 28)},
                                          {"level_num", r.f.at<unsigned>(z + 32)},
                                          {"resources", raw(resources)},
                                          {"visibility", raw(group(r.f, z + 40))},
                                          {"areas", raw(group(r.f, z + 64))}};
                            if (resources.first.invalid || resources.first.type != 5 ||
                                resources.count > 128) {
                                record["unknown"].push_back(
                                    {{"reason", "resource is not a supported model"}, {"group", state}});
                                continue;
                            }
                            auto &m = grids.at(resources.first.grid);
                            for (unsigned j = 0; j < resources.count; ++j) {
                                auto mp = m.element(7, 104, resources.first.index + j);
                                auto pos = point(m.f, mp + 16), rot = point(m.f, mp + 28),
                                     scale = point(m.f, mp + 40);
                                require(scale.x > 0 && scale.y > 0 && scale.z > 0 && scale.x <= 100 &&
                                            scale.y <= 100 && scale.z <= 100,
                                        "Unsupported effect scale");
                                Json model = {
                                    {"grid", resources.first.grid}, {"index", resources.first.index + j},
                                    {"position", xyz(pos)},         {"rotation", xyz(rot)},
                                    {"scale", xyz(scale)},          {"path_hash", m.f.at<Id>(mp + 64)},
                                    {"resource_state", state},      {"main_file", m.file}};
                                record["models"].push_back(std::move(model));
                            }
                        }
                    } else if (x.type != 15)
                        record["unknown"].push_back({{"unhandled_component", x.type}});
                } catch (const std::exception &e) {
                    record["unknown"].push_back(e.what());
                }
            }
            auto key = std::to_string(entity);
            if (!result.contains(key))
                result[key] = Json::array();
            result[key].push_back(std::move(record));
        }
    }
    return result;
}

void to_json(Json &j, const EffectGeometry &r) {
    auto packed = [](const auto &values) {
        using Value = typename std::decay_t<decltype(values)>::value_type;
        Bytes bytes(values.size() * sizeof(Value));
        if (!bytes.empty())
            std::memcpy(bytes.data(), values.data(), bytes.size());
        return Json::binary(std::move(bytes));
    };
    Json payload = {{"encoding", "le-f32-nav104-point12-v1"},
                    {"faces", packed(r.faces)},
                    {"collision", packed(r.collision)}};
    j = {{"id", r.id},
         {"source_entity", r.source_entity},
         {"dynamic_entity", r.dynamic_entity},
         {"origin", r.origin},
         {"model_id", r.model_id},
         {"model_path", r.model_path},
         {"position", xyz(r.position)},
         {"rotation", xyz(r.rotation)},
         {"scale", xyz(r.scale)},
         {"transform_verified", r.transform_verified},
         {"geometry_verified", r.geometry_verified},
         {"effect_binding_verified", r.effect_binding_verified},
         {"completion_verified", r.completion_verified},
         {"geometry_ready_verified", r.geometry_ready_verified},
         {"reversible", r.reversible},
         {"conditions", r.conditions},
         {"references", r.references},
         {"evidence", r.evidence},
         {"unknown", r.unknown},
         {"mesh", std::move(payload)}};
}
void from_json(const Json &j, EffectGeometry &r) {
    r.id = j.at("id");
    r.source_entity = j.value("source_entity", Id{});
    r.dynamic_entity = j.value("dynamic_entity", Id{});
    r.origin = j.value("origin", "");
    r.model_id = j.value("model_id", "");
    r.model_path = j.value("model_path", "");
    r.position = point(j.at("position"));
    r.rotation = point(j.at("rotation"));
    r.scale = point(j.at("scale"));
    r.transform_verified = j.value("transform_verified", false);
    r.geometry_verified = j.value("geometry_verified", false);
    r.effect_binding_verified = j.value("effect_binding_verified", false);
    r.completion_verified = j.value("completion_verified", false);
    r.geometry_ready_verified = j.value("geometry_ready_verified", false);
    r.reversible = j.value("reversible", true);
    r.conditions = j.value("conditions", Json::object());
    r.references = j.value("references", Json::object());
    r.evidence = j.value("evidence", Json::object());
    r.unknown = j.value("unknown", std::vector<std::string>{});
    if (j.contains("mesh")) {
        const auto &mesh = j.at("mesh");
        require(mesh.at("encoding") == "le-f32-nav104-point12-v1", "Invalid effect geometry encoding");
        auto unpack = [&](const char *key, auto &values) {
            using Value = typename std::decay_t<decltype(values)>::value_type;
            const auto &field = mesh.at(key);
            require(field.is_binary(), "Missing binary effect geometry");
            const auto &bytes = field.get_binary();
            require(bytes.size() <= support_byte_budget && bytes.size() % sizeof(Value) == 0,
                    "Invalid effect geometry size");
            values.resize(bytes.size() / sizeof(Value));
            if (!bytes.empty())
                std::memcpy(values.data(), bytes.data(), bytes.size());
        };
        unpack("faces", r.faces);
        unpack("collision", r.collision);
        require(r.collision.size() % 3 == 0, "Invalid effect collision triangles");
        auto valid = [](Point p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); };
        for (const auto &face : r.faces) {
            require(face.count >= 3 && face.count <= 6 && face.area < 32, "Invalid effect polygon");
            for (unsigned k = 0; k < face.count; ++k)
                require(valid(face.points[k]), "Invalid effect vertex");
            for (auto n : face.neighbours)
                require(n < std::int64_t(r.faces.size()), "Invalid effect neighbour");
        }
        for (auto p : r.collision)
            require(valid(p), "Invalid effect collision vertex");
    }
    require(!r.geometry_ready_verified || (r.transform_verified && r.geometry_verified &&
                                           r.effect_binding_verified && !r.faces.empty()),
            "Incomplete future effect geometry proof");
}

void load_effect_geometry(Scene &scene, const std::map<std::string, Bytes> &main_files, View string_paths,
                          const Json &operation_config, const EffectAssetResolver &resolve,
                          const Cancel &cancel, const std::map<std::string, FileEntry> &authoring_files) {
    scene.effects.clear();
    scene.effect_diagnostics = {{"generator_revision", effect_geometry_revision}, {"complete", false}};
    struct Request {
        Id source = 0, target = 0;
        std::string origin;
        Json conditions = Json::object(), references = Json::object(), facts = Json::object();
        bool binding = false, reversible = true;
    };
    std::vector<Request> requests;
    std::set<Id> wanted;
    std::map<Id, std::string> templates;
    std::map<Id,Json> source_identities;
    const auto &inventory=scene.interactives.empty()?scene.mechanisms:scene.interactives;
    for (const auto &m : inventory)
        if(const auto id=mechanisms::authoring::marker_key(m)) {
            templates[id]=m.value("template_id","");
            if(m.contains("script_id") && m["script_id"].is_number_unsigned())
                source_identities[id]={{"source_script_id",m["script_id"]},{"source_slot_id",m.value("slot_id",0u)}};
        }
    for (const auto &node : scene.mechanism_graph.value("nodes", Json::array())) {
        for (const auto &p : node.value("properties", Json::array())) {
            if (p.value("key", "") != "dynamic_entity_id" || p.value("type", 0) != 26 ||
                p.value("values", Json::array()).size() != 1)
                continue;
            auto id = p["values"][0].value("bits", Id{});
            if (!id)
                continue;
            Request q;
            q.source = node.at("id");
            q.target = id;
            q.origin = "authored dynamic entity reference";
            q.references = {{"property", p}, {"node_conditions", node.value("conditions", Json::object())}};
            requests.push_back(std::move(q));
            wanted.insert(id);
        }
    }
    Json operation_diagnostics;
    for(auto operation:operation_effects(scene.mechanism_graph,inventory,operation_config,operation_diagnostics)) {
        Request q;q.source=operation.source;q.target=operation.target;
        q.origin="verified component model-facts assignment";q.binding=true;q.reversible=operation.reversible;
        q.conditions=std::move(operation.conditions);q.references=std::move(operation.references);
        q.facts=std::move(operation.facts);wanted.insert(q.target);requests.push_back(std::move(q));
    }
    scene.effect_diagnostics["operations"]=std::move(operation_diagnostics);
    scene.effect_diagnostics["requested_dynamic_entities"] = wanted.size();
    scene.effect_diagnostics["operation_references"] = requests.size();
    const auto dynamic = dynamic_effect_models(main_files, wanted, cancel);
    std::set<Id> hashes;
    for (const auto &[id, records] : dynamic.items())
        for (const auto &r : records)
            for (const auto &m : r.at("models"))
                hashes.insert(m.at("path_hash").get<Id>());
    const auto paths = collision_paths(string_paths, hashes);
    std::map<std::string, BundleFiles> prefabs;
    std::map<std::string, Json> state_models;
    std::map<std::pair<Id, Id>, unsigned> variants;
    EffectNames names{authoring_files};
    // A CommonPerform input is a current-state binding, not an action that
    // promises state=1. Discover finite candidate values from its own MVSC,
    // and retain a separate equality predicate for each projected shape.
    std::vector<Request> projected_requests;
    for (auto &q : requests) {
        if (!q.references.contains("current_state_binding")) {
            projected_requests.push_back(std::move(q));
            continue;
        }
        try {
            const auto &binding = q.references.at("current_state_binding");
            const auto property = binding.at("property").get<std::string>();
            const auto model_id = binding.at("model_id").get<std::string>();
            require(q.binding && property == "state" && !model_id.empty() &&
                        model_id.find_first_of("/\\") == std::string::npos && model_id.find("..") == std::string::npos,
                    "Unsupported current model state binding");
            const auto &records = dynamic.at(std::to_string(q.target));
            require(records.size() == 1 && records[0].at("models").size() == 1 &&
                        records[0].at("model_state").at("model_id") == model_id,
                    "Current model state binding does not match its unique dynamic resource");
            auto [cached, fresh] = state_models.try_emplace(model_id);
            if (fresh) {
                const auto state_path = "Data/Json/Interactive/ModelViewStateControllerData/" + model_id + ".json";
                cached->second = parse_effect_states(authoring_files.at(state_path).read(),
                                                     [&](unsigned i) { return names(i); });
            }
            require(cached->second.value("modelId", "") == model_id, "Current state model identity mismatch");
            const auto candidates = effect_integer_state_candidates(cached->second, property);
            require(!candidates.empty(), "Model contains no finite integer state candidates");
            for (const auto value : candidates) {
                auto candidate = q;
                candidate.origin = "verified current component model-state binding";
                candidate.facts = {{property, value}};
                candidate.references["current_state_binding"]["initial_state_immediate"] =
                    effect_current_state_immediate(cached->second,candidate.facts);
                candidate.conditions = {{"kind", "entity_property"}, {"key_name", property},
                                        {"compare", "eq"}, {"value", value}};
                candidate.references["current_state_binding"]["candidate_value"] = value;
                projected_requests.push_back(std::move(candidate));
            }
        } catch (const std::exception &e) {
            cancellation(cancel);
            q.references["current_state_binding"]["unresolved"] = e.what();
            q.binding = false;
            projected_requests.push_back(std::move(q));
        }
    }
    requests = std::move(projected_requests);
    size_t budget = 0;
    for (const auto &q : requests) {
        cancellation(cancel);
        auto key = std::to_string(q.target);
        Json records = dynamic.value(key, Json::array());
        if (records.empty())
            records.push_back(
                {{"models", Json::array()}, {"unknown", Json::array({"dynamic entity not found"})}});
        auto &variant = variants[{q.source, q.target}];
        for (const auto &record : records) {
            auto models = record.value("models", Json::array());
            if (models.empty())
                models.push_back(Json::object());
            for (const auto &model : models) {
                EffectGeometry e;
                e.source_entity = q.source;
                e.dynamic_entity = q.target;
                e.id = recipe_id(scene.id, q.source, q.target, variant++);
                e.origin = q.origin;
                e.conditions = q.conditions;
                e.references = q.references;
                e.references["source_template_id"] = templates[q.source];
                if(auto identity=source_identities.find(q.source);identity!=source_identities.end())
                    e.references.update(identity->second);
                e.reversible = q.reversible;
                e.effect_binding_verified = q.binding;
                e.evidence = {{"dynamic_record", record}, {"model_record", model}};
                e.unknown = {"current operation completion is not observed",
                             "model-state-specific collider/navigation readiness is not verified"};
                if (!q.binding)
                    e.unknown.push_back("entity reference does not establish operation or successful state");
                try {
                    require(!model.empty(), "No supported dynamic model resource");
                    e.position = point(model.at("position"));
                    e.rotation = point(model.at("rotation"));
                    e.scale = point(model.at("scale"));
                    e.transform_verified = true;
                    e.model_path = paths.at(model.at("path_hash").get<Id>());
                    e.model_id = record.value("model_state", Json::object()).value("model_id", "");
                    require(e.model_path.ends_with(".prefab"), "Effect model is not a prefab");
                    auto [it, fresh] = prefabs.try_emplace(e.model_path);
                    if (fresh)
                        it->second = resolve(e.model_path);
                    Json components = Json::array();
                    size_t boxes = 0, meshes = 0;
                    for (const auto &[name, bytes] : it->second) {
                        if (name.ends_with(".resS") || name.ends_with(".resource"))
                            continue;
                        SerializedFile file(bytes);
                        for (const auto &o : file.objects) {
                            auto type = file.class_id(o);
                            if (type == 65)
                                ++boxes;
                            if (type == 64)
                                ++meshes;
                            if (type == 114) {
                                auto tree = file.read(o);
                                if (tree.contains("navmeshDataPath") || tree.contains("stateList") ||
                                    tree.contains("states") || tree.contains("m_Animator"))
                                    components.push_back(
                                        {{"file", name}, {"object", o.id}, {"data", std::move(tree)}});
                            }
                        }
                    }
                    e.evidence["navigation_hierarchy"] = navigation_hierarchy(it->second);
                    e.evidence["prefab_components"] = std::move(components);
                    e.evidence["prefab_box_colliders"] = boxes;
                    e.evidence["prefab_mesh_colliders"] = meshes;
                    try {
                        auto nav =
                            bridge_navigation(it->second, resolve, e.position, e.rotation, e.scale, true);
                        e.faces = std::move(nav.faces);
                        e.evidence["navigation_source"] =
                            "authored NavMeshMoveableSurface blueprint; ancestor activation deferred to "
                            "future-state proof";
                    } catch (const std::exception &ex) {
                        e.unknown.push_back(std::string("navigation: ") + ex.what());
                    }
                    try {
                        const auto volumes = door_volumes(it->second, e.position, e.rotation, e.scale);
                        const auto cube = collision_box();
                        for (const auto &box : volumes)
                            for (auto p : cube)
                                e.collision.push_back({box.center.x + box.axes[0].x * p.x +
                                                           box.axes[1].x * p.y + box.axes[2].x * p.z,
                                                       box.center.y + box.axes[0].y * p.x +
                                                           box.axes[1].y * p.y + box.axes[2].y * p.z,
                                                       box.center.z + box.axes[0].z * p.x +
                                                           box.axes[1].z * p.y + box.axes[2].z * p.z});
                        e.evidence["collision_source"] =
                            "enabled non-trigger prefab box colliders at default state";
                    } catch (const std::exception &ex) {
                        e.unknown.push_back(std::string("box collision: ") + ex.what());
                    }
                    if (meshes)
                        e.unknown.push_back("prefab mesh colliders need state-aware cooked-mesh resolution");
                    e.geometry_verified = !e.faces.empty() || !e.collision.empty();
                } catch (const std::exception &ex) {
                    cancellation(cancel);
                    e.unknown.push_back(ex.what());
                }
                if (q.binding && !e.model_path.empty() && !e.model_id.empty() &&
                    prefabs.contains(e.model_path)) {
                    try {
                        require(records.size() == 1 && models.size() == 1,
                                "Ambiguous dynamic resource shape");
                        const auto state_path =
                            "Data/Json/Interactive/ModelViewStateControllerData/" + e.model_id + ".json";
                        auto [cached, fresh] = state_models.try_emplace(e.model_id);
                        if (fresh)
                            cached->second = parse_effect_states(authoring_files.at(state_path).read(),
                                                                 [&](unsigned i) { return names(i); });
                        require(cached->second.value("modelId", "") == e.model_id,
                                "Effect state model identity mismatch");
                        const auto &facts=q.facts;
                        require(facts.is_object() && !facts.empty(),"Successful action has no verified model facts");
                        auto projection = resolve_effect_shapes(cached->second, facts);
                        e.evidence["future_state"] = {
                            {"source", state_path}, {"facts", facts}, {"projection", projection}};
                        Json witness;
                        if (!e.faces.empty() && effect_surface_ready(e.evidence.at("navigation_hierarchy"),
                                                                     projection, witness)) {
                            e.geometry_ready_verified = true;
                            e.evidence["future_geometry_witness"] = std::move(witness);
                            e.evidence["future_collision_verified"] = false;
                            std::erase(e.unknown,
                                       "model-state-specific collider/navigation readiness is not verified");
                            e.unknown.push_back(
                                "future collision outside the authored navigation surface is not verified");
                            increment(scene.effect_diagnostics, "verified_future_navigation");
                        } else {
                            e.unknown.push_back(
                                "future state does not prove this navigation hierarchy active");
                            if (e.evidence.value("prefab_mesh_colliders", size_t{}) > 0 &&
                                projection.value("verified", false)) {
                                auto colliders = effect_mesh_colliders(prefabs.at(e.model_path), e.position,
                                                                       e.rotation, e.scale, cancel);
                                auto projected = project_effect_colliders(colliders, projection, cancel);
                                Json shapes = Json::array();
                                size_t selected = projected.size();
                                for (size_t i = 0; i < projected.size(); ++i)
                                    if (!projected[i].collision.empty() &&
                                        (selected == projected.size() ||
                                         (!projected[selected].complete && projected[i].complete)))
                                        selected = i;
                                for (size_t i = 0; i < projected.size(); ++i) {
                                    auto &shape = projected[i];
                                    Json row = shape.evidence;
                                    row["faces"] = shape.faces.size();
                                    row["collision_triangles"] = shape.collision.size() / 3;
                                    if (i == selected) {
                                        e.faces = shape.faces;
                                        e.collision = shape.collision;
                                        e.geometry_verified = !e.collision.empty();
                                        e.evidence["selected_collision_shape"] = i;
                                        e.evidence["future_prefab_collision_complete"] = shape.complete;
                                        row["geometry_storage"] = "recipe-mesh";
                                    } else if (!shape.collision.empty()) {
                                        EffectGeometry alternative;
                                        alternative.faces = shape.faces;
                                        alternative.collision = shape.collision;
                                        row["mesh"] = Json(alternative).at("mesh");
                                    }
                                    shapes.push_back(std::move(row));
                                }
                                e.evidence["future_collision_shapes"] = std::move(shapes);
                                e.evidence["geometry_kind"] = "derived-standing-candidates";
                                const bool single_shape=projected.size()==1 && projected.front().complete &&
                                    !projected.front().faces.empty() && !projected.front().collision.empty();
                                e.evidence["future_collision_applied_to_planner"] = single_shape;
                                std::erase(e.unknown,
                                           "prefab mesh colliders need state-aware cooked-mesh resolution");
                                if(!single_shape)e.unknown.push_back("future collision needs a unique complete shape with standing surfaces");
                                if (e.geometry_verified)
                                    increment(scene.effect_diagnostics, "decoded_future_collider_candidates");
                                // This is one complete conditional body, not a
                                // union of possible forms. The shared planner
                                // validates actual footprint and body clearance.
                                e.geometry_ready_verified = single_shape;
                                if(single_shape) {
                                    std::erase(e.unknown,"model-state-specific collider/navigation readiness is not verified");
                                    e.evidence["future_geometry_witness"]={{"source","single-complete-projected-physical-body"}};
                                    increment(scene.effect_diagnostics,"verified_future_physical_surfaces");
                                }
                            }
                        }
                    } catch (const std::exception &ex) {
                        cancellation(cancel);
                        e.unknown.push_back(std::string("future state: ") + ex.what());
                    }
                }
                budget += e.faces.size() * sizeof(NavigationFace) + e.collision.size() * sizeof(Point) +
                          e.evidence.dump().size();
                require(budget <= support_byte_budget, "Effect geometry payload budget exceeded");
                if (e.transform_verified)
                    increment(scene.effect_diagnostics, "resolved_transforms");
                if (e.geometry_verified)
                    increment(scene.effect_diagnostics, "geometry_candidates");
                if (e.effect_binding_verified)
                    increment(scene.effect_diagnostics, "verified_effect_bindings");
                scene.effects.push_back(std::move(e));
            }
        }
    }
    // Full geometry/provenance already belongs to Scene.supports/connections.
    // Keep diagnostics bounded because the runtime publishes it repeatedly.
    Json support_counts = {{"patches", scene.supports.size()},
                           {"faces", 0},
                           {"collision_triangles", 0},
                           {"activation_kinds", Json::object()}};
    for (const auto &p : scene.supports) {
        increment(support_counts, "faces", p.faces.size());
        increment(support_counts, "collision_triangles", p.collision.size() / 3);
        const auto kind = p.activation.value("kind", "unknown");
        auto &kinds = support_counts["activation_kinds"];
        kinds[kind] = kinds.value(kind, size_t{}) + 1;
    }
    Json bridge_counts = {{"decks", 0}, {"faces", 0}, {"activation", "requires mechanism live state"}};
    for (const auto &c : scene.connections)
        if (!c.deck.empty()) {
            increment(bridge_counts, "decks");
            increment(bridge_counts, "faces", c.deck.size());
        }
    scene.effect_diagnostics["reusable_geometry"] = {{"dynamic_support", std::move(support_counts)},
                                                     {"authored_bridge", std::move(bridge_counts)}};
    scene.effect_diagnostics["recipes"] = scene.effects.size();
    scene.effect_diagnostics["estimated_payload_bytes"] = budget;
    scene.effect_diagnostics["complete"] = true;
}
Json effect_geometry_summary(const Scene &s) {
    Json rows = Json::array();
    for (const auto &e : s.effects) {
        Json j = e;
        j.erase("mesh");
        j["faces"] = e.faces.size();
        j["collision_triangles"] = e.collision.size() / 3;
        bounds(j, e.collision);
        if (!j.contains("bounds")) {
            std::vector<Point> p;
            for (const auto &f : e.faces)
                for (unsigned i = 0; i < f.count; ++i)
                    p.push_back(f.points[i]);
            bounds(j, p);
        }
        rows.push_back(std::move(j));
    }
    return {{"scene", s.id},
            {"version", s.version},
            {"counts", s.effect_diagnostics},
            {"recipes", std::move(rows)},
            {"warnings", s.warnings}};
}
} // namespace endfield_map::assets
