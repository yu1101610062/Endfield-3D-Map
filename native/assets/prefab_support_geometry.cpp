#include "prefab_support_geometry.hpp"
#include "effects.hpp"
#include "supports.hpp"
#include <cmath>
#include <memory>
#include <string_view>
#include <tuple>

namespace endfield_map::assets {
namespace {
using Id = std::int64_t;
using Key = std::pair<std::string, Id>;
constexpr int multi_collider = 135183052;
constexpr std::size_t diagnostic_limit = 64;
// PhysHelper reads ordinary, MultiCollider and ECS options through the same
// ColliderOptions enum; a serialization format cannot change floor eligibility.
bool supported_options(unsigned flags) { return supported_stationary_support_options(flags); }
bool flag(const Json &v) {
    if (v.is_boolean()) return v.get<bool>();
    require(v.is_number_integer(), "Invalid prefab physics flag");
    const auto n = v.get<std::int64_t>();
    require(n == 0 || n == 1, "Invalid prefab physics flag value");
    return n != 0;
}
Id local_reference(const Json &v) {
    require(v.at("m_FileID").get<int>() == 0, "External prefab hierarchy reference");
    return v.at("m_PathID").get<Id>();
}
bool physics_type(int type) {
    return type == multi_collider || type == 56 || type == 64 || type == 65 ||
           type == 135 || type == 136 || type == 143 || type == 146 || type == 154;
}
bool driver_type(int type) { return type == 54 || type == 95 || type == 111; }
bool finite(Point p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
           std::abs(p.x) < 1e6f && std::abs(p.y) < 1e6f && std::abs(p.z) < 1e6f;
}
Point point(const Json &v) {
    Point p{v.at("x"), v.at("y"), v.at("z")};
    require(finite(p), "Invalid prefab shape coordinate");
    return p;
}
Json vector(Point p) { return {{"x", p.x}, {"y", p.y}, {"z", p.z}}; }
Json pose(const Json &position, const Json &rotation, const Json &scale) {
    return {{"position", position}, {"rotation", rotation}, {"scale", scale}};
}
std::vector<Point> box(Point size, Point center = {}) {
    require(finite(size) && finite(center) && size.x > 0 && size.y > 0 && size.z > 0,
            "Invalid prefab box size");
    auto result = collision_box();
    for (auto &p : result)
        p = {center.x + p.x * size.x * .5f, center.y + p.y * size.y * .5f,
             center.z + p.z * size.z * .5f};
    return result;
}
void increment(Json &j, const char *key) { j[key] = j.value(key, std::size_t{}) + 1; }
void issue(PrefabSupportGeometry &out, const Json &row, std::string reason) {
    out.complete = false;
    increment(out.diagnostics, "unresolved_count");
    auto &list = out.diagnostics["unresolved"];
    if (list.size() < diagnostic_limit)
        list.push_back({{"file", row.value("file", "")}, {"id", row.value("id", Id{})},
                        {"type", row.value("type", 0)}, {"reason", std::move(reason)}});
}
void append(PrefabSupportGeometry &out, const std::vector<Point> &local, const Json &chain,
            Point position, Point rotation, Point scale, bool walkable) {
    require(!local.empty() && local.size() % 3 == 0, "Missing prefab physical triangles");
    require(local.size() <= support_byte_budget / sizeof(Point) &&
                out.collision.size() <= support_byte_budget / sizeof(Point) - local.size(),
            "Prefab collision byte budget exceeded");
    auto world = effect_transform_collision(local, chain, position, rotation, scale);
    out.collision.insert(out.collision.end(), world.begin(), world.end());
    if (walkable)
        out.standing_collision.insert(out.standing_collision.end(), world.begin(), world.end());
    else
        increment(out.diagnostics, "blocker_only_shapes");
    increment(out.diagnostics, "decoded_shapes");
}

// Same supported PhysX triangle format as collision_mesh, but selected by exact
// object ID. A duplicate mesh label cannot redirect this decoder to another mesh.
std::vector<Point> cooked_mesh(View raw, const Cancel &cancel) {
    constexpr std::array<std::uint8_t, 8> magic{'N', 'X', 'S', 1, 'M', 'E', 'S', 'H'};
    auto at = std::search(raw.begin(), raw.end(), magic.begin(), magic.end());
    require(at != raw.end(), "Missing cooked prefab triangle mesh");
    require(std::search(at + magic.size(), raw.end(), magic.begin(), magic.end()) == raw.end(),
            "Ambiguous cooked prefab triangle mesh");
    Cursor r(raw);
    r.seek(std::size_t(at - raw.begin()) + magic.size());
    require(r.get<unsigned>() == 15 && r.get<unsigned>() == 1, "Unsupported prefab cooked mesh version");
    auto type = r.get<unsigned>();
    auto n = checked_size(r.get<unsigned>(), 4000000);
    auto triangles = checked_size(r.get<unsigned>(), support_byte_budget / (3 * sizeof(Point)));
    require((type == 6 || type == 10) && n && triangles, "Unsupported prefab cooked mesh indices");
    std::vector<Point> vertices;
    vertices.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        if (!(i % 4096)) cancellation(cancel);
        Point p{r.get<float>(), r.get<float>(), r.get<float>()};
        require(finite(p), "Invalid prefab cooked mesh vertex");
        vertices.push_back(p);
    }
    std::vector<Point> result;
    result.reserve(triangles * 3);
    for (std::size_t i = 0; i < triangles * 3; ++i) {
        if (!(i % 4096)) cancellation(cancel);
        auto index = type == 6 ? r.get<std::uint8_t>() : r.get<std::uint16_t>();
        require(index < n, "Prefab cooked mesh index out of bounds");
        result.push_back(vertices[index]);
    }
    return result;
}
} // namespace

PrefabSupportGeometry decode_prefab_support_objects(
    const Json &rows, const PrefabSupportMeshResolver &resolve, Point position,
    Point rotation, Point scale, const Cancel &cancel, const PrefabSupportPhysicsPolicy &policy) {
    PrefabSupportGeometry out;
    out.complete = true;
    out.diagnostics = {{"root_transform_replaced", true}, {"unresolved", Json::array()},
                       {"geometry_kind", "default-prefab-physical-collision"},
                       {"accepted_stationary_option_mask", stationary_support_option_mask},
                       {"physics_profile", {{"walkable_layers", policy.walkable_layers},
                                            {"collidable_layers", policy.collidable_layers},
                                            {"resource_version", policy.resource_version}}},
                       {"profile_version_binding", "caller-responsibility"},
                       {"activation_proven", false}, {"standing_limit_degrees", 46}};
    try {
        cancellation(cancel);
        require(policy.resource_version != 0, "Prefab character physics profile is unavailable");
        require(rows.is_array() && rows.size() <= 200000, "Invalid prefab object table");
        std::map<Key, const Json *> objects, transforms;
        std::map<Key, Key> by_object;
        std::map<Key, std::vector<const Json *>> drivers;
        std::vector<const Json *> colliders;
        std::set<Key> identities;
        for (const auto &row : rows) {
            cancellation(cancel);
            const auto file = row.at("file").get<std::string>();
            const auto id = row.at("id").get<Id>();
            const auto type = row.at("type").get<int>();
            const auto &data = row.at("data");
            require(!file.empty() && id && identities.emplace(file, id).second && data.is_object(),
                    "Invalid or duplicate prefab object identity");
            if (type == 1) objects.emplace(Key{file, id}, &data);
            else if (type == 4) {
                auto owner = Key{file, local_reference(data.at("m_GameObject"))};
                require(by_object.emplace(owner, Key{file, id}).second, "Duplicate prefab object transform");
                transforms.emplace(Key{file, id}, &data);
            } else if (driver_type(type)) {
                drivers[{file, local_reference(data.at("m_GameObject"))}].push_back(&row);
            } else if (physics_type(type) || (data.contains("m_IsTrigger") && data.contains("m_GameObject")))
                colliders.push_back(&row);
        }
        require(!transforms.empty(), "Prefab hierarchy is unavailable");
        std::set<Key> roots;
        std::map<std::tuple<std::string, int, Id>, std::vector<Point>> mesh_cache;
        for (const auto *item : colliders) {
            cancellation(cancel);
            const auto &row = *item, &c = row.at("data");
            increment(out.diagnostics, "colliders");
            try {
                if (!flag(c.at("m_Enabled")) || flag(c.at("m_IsTrigger"))) {
                    increment(out.diagnostics, "excluded_disabled_or_trigger");
                    continue;
                }
                const auto file = row.at("file").get<std::string>();
                const auto type = row.at("type").get<int>();
                const auto owner = Key{file, local_reference(c.at("m_GameObject"))};
                const auto &layer_value = objects.at(owner)->at("m_Layer");
                require(layer_value.is_number_integer(), "Prefab collider layer is missing or noninteger");
                const auto layer = layer_value.get<std::int64_t>();
                require(layer >= 0 && layer < 32, "Prefab collider layer is out of range");
                const auto layer_bit = std::uint32_t{1} << unsigned(layer);
                if (!(policy.collidable_layers & layer_bit)) {
                    increment(out.diagnostics, "excluded_noncollidable_layer");
                    continue;
                }
                const bool walkable = (policy.walkable_layers & layer_bit) != 0;
                Json chain = Json::array();
                std::vector<Key> ancestors;
                std::set<Key> visited;
                bool active = true;
                Key root;
                for (auto current = by_object.at(owner); current.second;) {
                    require(visited.size() < 128 && visited.insert(current).second, "Cyclic prefab hierarchy");
                    const auto &tr = *transforms.at(current);
                    const auto go_id = Key{file, local_reference(tr.at("m_GameObject"))};
                    const auto &go = *objects.at(go_id);
                    active &= flag(go.at("m_IsActive"));
                    ancestors.push_back(go_id);
                    const auto parent = local_reference(tr.at("m_Father"));
                    if (parent)
                        chain.push_back(pose(tr.at("m_LocalPosition"), tr.at("m_LocalRotation"), tr.at("m_LocalScale")));
                    else root = current; // Replace, never multiply, the prefab root TRS.
                    current = {file, parent};
                }
                if (!active) { increment(out.diagnostics, "excluded_inactive"); continue; }
                require(root.second != 0, "Missing prefab hierarchy root");
                roots.insert(root);
                for (const auto &go : ancestors) {
                    for (const auto *driver : drivers[go]) {
                        const auto &d = driver->at("data");
                        const auto dt = driver->at("type").get<int>();
                        if (dt == 54)
                            require(flag(d.at("m_IsKinematic")), "Collider has dynamic Rigidbody ancestor");
                        else
                            require(!flag(d.at("m_Enabled")), "Collider has enabled Animator or Animation ancestor");
                    }
                }
                require(supported_options(c.value("m_ColliderOptions", 0u)), "Unsupported prefab collider options");
                auto mesh = [&](const Json &reference) -> const std::vector<Point> & {
                    const auto fid = reference.at("m_FileID").get<int>();
                    const auto mid = reference.at("m_PathID").get<Id>();
                    require(fid >= 0 && mid && bool(resolve), "Invalid prefab mesh pointer or resolver");
                    auto key = std::tuple{file, fid, mid};
                    auto found = mesh_cache.find(key);
                    if (found != mesh_cache.end()) return found->second;
                    auto decoded = resolve(file, fid, mid);
                    require(!decoded.empty() && decoded.size() % 3 == 0 &&
                                decoded.size() <= support_byte_budget / sizeof(Point),
                            "Missing or oversized prefab physical mesh");
                    return mesh_cache.emplace(std::move(key), std::move(decoded)).first->second;
                };
                if (type == 65) {
                    append(out, box(point(c.at("m_Size")), point(c.at("m_Center"))), chain,
                           position, rotation, scale, walkable);
                } else if (type == 64) {
                    require(!flag(c.at("m_Convex")), "Unsupported prefab convex mesh collider");
                    append(out, mesh(c.at("m_Mesh")), chain, position, rotation, scale, walkable);
                } else if (type == multi_collider) {
                    const auto &complex = c.at("m_ComplexMesh");
                    require(complex.at("m_FileID").get<int>() == 0 && complex.at("m_PathID").get<Id>() == 0,
                            "Unsupported prefab complex mesh collider");
                    for (const char *kind : {"m_MeshColliders", "m_BoxColliders", "m_ConvexMeshColliders",
                                             "m_CapsuleColliders", "m_SphereColliders"}) {
                        const auto &shapes = c.at(kind);
                        require(shapes.is_array() && shapes.size() <= 4096, "Invalid prefab multi-collider shape list");
                        for (const auto &shape : shapes) {
                            cancellation(cancel);
                            if (flag(shape.at("isTrigger"))) {
                                increment(out.diagnostics, "excluded_trigger_shapes"); continue;
                            }
                            try {
                                require(supported_options(shape.at("gameplayOption").get<unsigned>()),
                                        "Unsupported prefab shape gameplay flags");
                                auto shape_chain = chain;
                                if (std::string_view(kind) == "m_MeshColliders") {
                                    shape_chain.insert(shape_chain.begin(), pose(shape.at("position"), shape.at("rotation"), shape.at("scale")));
                                    append(out, mesh(shape.at("mesh")), shape_chain, position, rotation, scale, walkable);
                                } else if (std::string_view(kind) == "m_BoxColliders") {
                                    shape_chain.insert(shape_chain.begin(), pose(shape.at("position"), shape.at("rotation"), vector({1, 1, 1})));
                                    append(out, box(point(shape.at("size"))), shape_chain, position, rotation, scale, walkable);
                                } else
                                    throw std::runtime_error("Unsupported prefab physical shape");
                            } catch (const std::exception &e) { cancellation(cancel); issue(out, row, e.what()); }
                        }
                    }
                } else
                    throw std::runtime_error("Unsupported prefab collider class");
            } catch (const std::exception &e) { cancellation(cancel); issue(out, row, e.what()); }
        }
        // A dependency bundle containing a second prefab cannot be flattened
        // at the requested root pose. Names are not an identity workaround.
        require(roots.size() <= 1, "Ambiguous prefab collision roots");
        out.diagnostics["root_count"] = roots.size();
        out.diagnostics["resolved_mesh_count"] = mesh_cache.size();
        out.faces = support_faces(out.standing_collision, cancel);
    } catch (const std::exception &e) { cancellation(cancel); issue(out, Json::object(), e.what()); }
    out.diagnostics["complete"] = out.complete;
    out.diagnostics["triangle_count"] = out.collision.size() / 3;
    out.diagnostics["standing_triangle_count"] = out.standing_collision.size() / 3;
    out.diagnostics["support_face_count"] = out.faces.size();
    return out;
}

PrefabSupportGeometry decode_prefab_support_geometry(
    const BundleFiles &prefab, const std::string &path, const AssetDependencyResolver &dependency,
    Point position, Point rotation, Point scale, const Cancel &cancel, const PrefabSupportPhysicsPolicy &policy) {
    Json objects = Json::array();
    try {
        cancellation(cancel);
        require(policy.resource_version != 0, "Prefab character physics profile is unavailable");
        std::map<std::string, std::unique_ptr<SerializedFile>> sources;
        for (const auto &[name, bytes] : prefab) {
            cancellation(cancel);
            if (name.ends_with(".resS") || name.ends_with(".resource")) continue;
            auto file = std::make_unique<SerializedFile>(bytes);
            for (const auto &o : file->objects) {
                cancellation(cancel);
                const auto type = file->class_id(o);
                if (type == 1 || type == 4 || physics_type(type) || driver_type(type) || type > 1000)
                    objects.push_back({{"file", name}, {"id", o.id}, {"type", type}, {"data", file->read(o)}});
            }
            sources.emplace(name, std::move(file));
        }
        std::map<std::string, BundleFiles> dependencies;
        std::map<std::pair<std::string, Id>, std::vector<Point>> mesh_cache;
        auto resolve = [&](const std::string &owner, int file_id, Id mesh_id) -> std::vector<Point> {
            cancellation(cancel);
            auto &owner_file = *sources.at(owner);
            require(file_id >= 0 && std::size_t(file_id) <= owner_file.external_names.size(),
                    "Invalid prefab mesh external file ID");
            auto source_name = owner;
            const BundleFiles *bundle = &prefab;
            if (file_id) {
                require(bool(dependency), "Prefab dependency resolver unavailable");
                const auto &external = owner_file.external_names.at(std::size_t(file_id) - 1);
                source_name = external.substr(external.find_last_of("/\\") + 1);
                auto found = dependencies.find(external);
                if (found == dependencies.end())
                    found = dependencies.emplace(external, dependency(path, external)).first;
                bundle = &found->second;
            }
            const auto key = std::pair{source_name, mesh_id};
            if (auto found = mesh_cache.find(key); found != mesh_cache.end()) return found->second;
            // Match the exact serialized external filename before PathID. The
            // dependency resolver itself is limited to direct authored edges.
            auto payload = bundle->find(source_name);
            require(payload != bundle->end(), "Exact prefab mesh serialized file missing");
            SerializedFile file(payload->second);
            const UnityObject *selected = nullptr;
            for (const auto &o : file.objects) if (o.id == mesh_id) {
                require(!selected && file.class_id(o) == 43, "Ambiguous or non-mesh prefab object pointer");
                selected = &o;
            }
            require(selected != nullptr, "Exact prefab mesh object missing");
            auto decoded = cooked_mesh(slice(payload->second, selected->offset, selected->size), cancel);
            mesh_cache.emplace(key, decoded);
            return decoded;
        };
        auto out = decode_prefab_support_objects(objects, resolve, position, rotation, scale, cancel, policy);
        out.diagnostics["path"] = path;
        out.diagnostics["dependency_count"] = dependencies.size();
        return out;
    } catch (const std::exception &e) {
        cancellation(cancel);
        PrefabSupportGeometry out;
        out.diagnostics = {{"complete", false}, {"path", path}, {"reason", e.what()},
                           {"physics_profile", {{"walkable_layers", policy.walkable_layers},
                                                {"collidable_layers", policy.collidable_layers},
                                                {"resource_version", policy.resource_version}}}};
        return out;
    }
}
} // namespace endfield_map::assets
