#include "prefab_supports.hpp"
#include "prefab_support_geometry.hpp"
#include "support_activation.hpp"
#include "supports.hpp"
#include "effects.hpp"
#include "collision.hpp"
#include <cmath>

namespace endfield_map::assets {
namespace {
constexpr auto movement_profile_path =
    "assets/beyond/dynamicassets/gamedata/gameplayconfig/movementsetting/movementsetting_default.asset";
}
PrefabSupportPhysicsPolicy read_prefab_support_physics_policy(Installation &installed, const Cancel &cancel) {
    PrefabSupportPhysicsPolicy profile;
    bool found = false;
    for (const auto &[name, bytes] : installed.dynamic_asset(movement_profile_path, cancel)) {
        cancellation(cancel);
        if (name.ends_with(".resS") || name.ends_with(".resource")) continue;
        SerializedFile file(bytes);
        for (const auto &object : file.objects) {
            if (file.class_id(object) != 114) continue;
            Json data;
            try { data = file.read_fields(object, {"_walkableLayers", "_collidableLayers"}); }
            catch (const std::exception &) { continue; }
            require(!found, "Ambiguous player movement collision profile");
            profile.walkable_layers = data.at("_walkableLayers").at("m_Bits").get<std::uint32_t>();
            profile.collidable_layers = data.at("_collidableLayers").at("m_Bits").get<std::uint32_t>();
            profile.resource_version = installed.version;
            require(profile.walkable_layers && profile.collidable_layers &&
                    !(profile.walkable_layers & ~profile.collidable_layers), "Invalid player movement layer masks");
            found = true;
        }
    }
    require(found, "Player movement collision profile is unavailable");
    return profile;
}
void append_prefab_supports(Installation &installed, const std::string &scene,
    const std::map<std::string, Bytes> &main_files, View string_paths, const std::map<int, Json> &map_configs,
    const std::set<Coord> *level_grids, std::vector<SupportPatch> &patches, Json &counts,
    const Cancel &cancel, const PrefabSupportPhysicsPolicy &physics) {
    auto increment = [&](const char *key, size_t n = 1) { counts[key] = counts.value(key, size_t{}) + n; };
    require(physics.resource_version == installed.version && physics.walkable_layers && physics.collidable_layers,
            "Prefab movement collision profile is unavailable or stale");
    counts["prefab_physics_profile"] = {{"source", movement_profile_path}, {"resource_version", physics.resource_version},
                                        {"walkable_layers", physics.walkable_layers},
                                        {"collidable_layers", physics.collidable_layers}};
    const auto models = dynamic_prefab_support_models(scene, main_files, level_grids,
                                                      counts["prefab_metadata"], cancel);
    std::set<std::uint64_t> wanted, ids;
    size_t bytes_used = 0;
    for (const auto &patch : patches) {
        ids.insert(patch.id);
        bytes_used += patch.collision.size() * sizeof(Point) + patch.faces.size() * sizeof(NavigationFace);
    }
    for (const auto &model : models) wanted.insert(model.at("path_hash").get<std::uint64_t>());
    const auto paths = collision_paths(string_paths, wanted);
    std::map<std::string, PrefabSupportGeometry> cache;
    std::map<std::string, std::string> failures;
    size_t cache_bytes = 0;
    auto point = [](const Json &value) {
        Point p{value.at(0), value.at(1), value.at(2)};
        require(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z),
                "Invalid prefab resource transform");
        return p;
    };
    for (const auto &model : models) {
        cancellation(cancel);
        increment("prefab_candidates");
        std::string path;
        try {
            auto activation = model.at("activation");
            if (activation.contains("predicates")) for (auto &predicate : activation["predicates"]) {
                if (predicate.value("kind", "") != "map_var") continue;
                auto config = map_configs.find(predicate.value("map_id_key", -1));
                if (config == map_configs.end()) {
                    activation["kind"] = "unknown";
                    activation["reason"] = "unresolved authored map identifier";
                    continue;
                }
                predicate["map_id"] = config->second.at("mapIdStr");
                const auto key = std::to_string(predicate.value("key", -1));
                const auto names = config->second.value("mapVarNumId2Name", Json::object());
                if (names.is_object() && names.contains(key) && names[key].is_string())
                    predicate["key_name"] = names[key];
                else {
                    const auto by_name = config->second.value("mapVarName2NumId", Json::object());
                    if (by_name.is_object()) for (const auto &[name, value] : by_name.items())
                        if (value.is_number_integer() && value == predicate.at("key")) {
                            predicate["key_name"] = name; break;
                        }
                }
            }
            if (activation.value("kind", "unknown") == "unknown" && !activation.contains("root_control")) {
                increment("prefab_unresolved_conditions");
                continue;
            }
            path = paths.at(model.at("path_hash").get<std::uint64_t>());
            require(path.ends_with(".prefab"), "Dynamic model resource is not a prefab");
            if (auto error = failures.find(path); error != failures.end())
                throw std::runtime_error(error->second);
            auto found = cache.find(path);
            if (found == cache.end()) {
                try {
                    auto geometry = decode_prefab_support_geometry(installed.dynamic_asset(path, cancel), path,
                        [&](const std::string &owner, const std::string &external) {
                            return installed.dynamic_dependency(owner, external, cancel);
                        }, {}, {}, {1, 1, 1}, cancel, physics);
                    // Cache root-local physics once; instance slope tests happen
                    // after the full authored TRS, including nonuniform scale.
                    geometry.faces.clear();
                    const auto size = (geometry.collision.size() + geometry.standing_collision.size()) * sizeof(Point);
                    require(size <= support_byte_budget, "Prefab physical geometry exceeds budget");
                    if (cache_bytes + size > support_byte_budget) { cache.clear(); cache_bytes = 0; }
                    cache_bytes += size;
                    found = cache.emplace(path, std::move(geometry)).first;
                    increment("prefab_assets_decoded");
                } catch (const std::exception &e) {
                    cancellation(cancel);
                    failures.emplace(path, e.what());
                    throw;
                }
            }
            const auto &geometry = found->second;
            if (!geometry.complete) {
                increment("prefab_incomplete_instances");
                if (counts.value("prefab_unknown_examples", Json::array()).size() < 24)
                    counts["prefab_unknown_examples"].push_back({{"path", path}, {"details", geometry.diagnostics}});
                continue;
            }
            if (geometry.collision.empty()) { increment("prefab_without_collision"); continue; }
            const auto position = point(model.at("position")), rotation = point(model.at("rotation")),
                       scale = point(model.at("scale"));
            require(scale.x > 0 && scale.y > 0 && scale.z > 0 &&
                    scale.x <= 100 && scale.y <= 100 && scale.z <= 100, "Unsupported prefab resource scale");
            SupportPatch patch;
            patch.chunk = "prefab-resource:" + std::to_string(model.at("grid").get<unsigned>());
            patch.row = model.at("index");
            patch.shape = 0x40000000u;
            patch.id = support_id(scene, patch.chunk, patch.row, patch.shape);
            patch.name = path;
            patch.resource_group = model.at("resource_group");
            patch.activation = activation;
            patch.provenance = model.at("provenance");
            patch.provenance["kind"] = "dynamic-prefab-physical-body";
            patch.provenance["model_path"] = path;
            patch.provenance["position"] = model.at("position");
            patch.provenance["rotation"] = model.at("rotation");
            patch.provenance["scale"] = model.at("scale");
            patch.provenance["root_transform_replaced"] = true;
            patch.provenance["generator_revision"] = support_generator_revision;
            patch.provenance["physical_geometry"] = geometry.diagnostics;
            patch.collision = effect_transform_collision(geometry.collision, Json::array(), position, rotation, scale);
            Point low = patch.collision.front(), high = low;
            for (auto p : patch.collision) {
                low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
                high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
            }
            if (level_grids && !intersects_level_grids(low, high, *level_grids)) {
                increment("prefab_spatially_unrelated_instances"); continue;
            }
            patch.provenance["physical_bounds"] = {{low.x, low.y, low.z}, {high.x, high.y, high.z}};
            const auto standing = effect_transform_collision(geometry.standing_collision, Json::array(), position, rotation, scale);
            patch.faces = support_faces(standing, cancel);
            const auto size = patch.collision.size() * sizeof(Point) + patch.faces.size() * sizeof(NavigationFace);
            if (bytes_used + size > 2 * support_byte_budget) { increment("prefab_budget_omissions"); continue; }
            require(ids.insert(patch.id).second, "Dynamic prefab support identity collision");
            bytes_used += size;
            increment("prefab_patches");
            increment("prefab_faces", patch.faces.size());
            increment("prefab_collision_triangles", patch.collision.size() / 3);
            patches.push_back(std::move(patch));
        } catch (const std::exception &e) {
            cancellation(cancel);
            increment("prefab_failed_instances");
            counts["last_prefab_error"] = e.what();
            if (counts.value("prefab_error_examples", Json::array()).size() < 24)
                counts["prefab_error_examples"].push_back({{"path", path}, {"error", e.what()}});
        }
    }
}
}
