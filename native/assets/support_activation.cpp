#include "support_activation.hpp"
#include <tuple>
#include <cmath>

namespace endfield_map::assets {
namespace {
struct Flat {
    View b;
    template <class T> T at(size_t p) const {
        return Cursor(slice(b, p, sizeof(T))).get<T>();
    }
    size_t ref(size_t p) const {
        require(p != 0, "Missing activation reference");
        auto n = at<std::uint32_t>(p);
        require(n <= b.size() && p < b.size() - n, "Invalid activation reference");
        return p + n;
    }
    std::vector<size_t> table(size_t p) const {
        auto v = std::int64_t(p) - at<std::int32_t>(p);
        require(v >= 0 && size_t(v) < b.size(), "Invalid activation table");
        auto n = at<std::uint16_t>(size_t(v));
        require(n >= 4 && n % 2 == 0 && n < 1024, "Invalid activation fields");
        std::vector<size_t> out;
        for (size_t i = 4; i < n; i += 2) {
            auto x = at<std::uint16_t>(size_t(v) + i);
            out.push_back(x ? p + x : 0);
        }
        return out;
    }
    std::vector<size_t> vector(size_t p) const {
        auto q = ref(p), n = checked_size(at<std::uint32_t>(q), 1000000);
        slice(b, q + 4, n * 4);
        std::vector<size_t> out;
        for (size_t i = 0; i < n; ++i)
            out.push_back(ref(q + 4 + 4 * i));
        return out;
    }
};
struct Index {
    bool invalid;
    std::uint32_t type, grid, index;
};
struct Group {
    Index first;
    std::uint32_t count, total;
};
Index index(const Flat &f, size_t p) {
    return {f.at<std::uint8_t>(p) != 0, f.at<std::uint32_t>(p + 4), f.at<std::uint32_t>(p + 8),
            f.at<std::uint32_t>(p + 12)};
}
Group group(const Flat &f, size_t p) {
    return {index(f, p), f.at<std::uint32_t>(p + 16), f.at<std::uint32_t>(p + 20)};
}
struct Grid {
    Flat f;
    std::string file;
    unsigned id;
    std::vector<size_t> fields;
    std::pair<size_t, size_t> array(unsigned field, size_t stride) const {
        if (field >= fields.size() || !fields[field])
            return {};
        auto p = f.ref(fields[field]);
        auto n = checked_size(f.at<std::uint32_t>(p), 1000000);
        slice(f.b, p + 4, n * stride);
        return {p + 4, n};
    }
    size_t element(unsigned field, size_t stride, unsigned i) const {
        auto [p, n] = array(field, stride);
        require(i < n, "Activation index outside grid");
        return p + stride * i;
    }
};
using Key = std::pair<unsigned, unsigned>;
struct Owner {
    unsigned grid, index;
};
Json unknown(std::string reason) {
    return {{"kind", "unknown"}, {"reason", std::move(reason)}};
}
// A nonempty state/area list is not presumed active. Area zero is the authored
// default area; all other visibility predicates require additional live data.
bool default_visible(const std::map<unsigned, Grid> &grids, const Flat &f, size_t p) {
    for (unsigned j = 0; j < 2; ++j) {
        auto g = group(f, p + 24 * j);
        if (g.first.invalid || !g.count)
            continue;
        if (g.first.type != 49 || g.count > 1000000)
            return false;
        auto it = grids.find(g.first.grid);
        if (it == grids.end())
            return false;
        for (unsigned k = 0; k < g.count; ++k) {
            auto at = it->second.element(3, 4, g.first.index + k);
            if (it->second.f.at<std::int32_t>(at) != 0)
                return false;
        }
    }
    return true;
}
const char *comparison(unsigned i) {
    static constexpr const char *ops[]{"eq", "ne", "gt", "ge", "lt", "le"};
    return i < 6 ? ops[i] : nullptr;
}
using OwnershipMap = std::map<Key, std::vector<Owner>>;
struct ResourceOwnership { OwnershipMap group_resources, resource_roots; };
const std::vector<Owner> &owner_list(const OwnershipMap &map, Key key) {
    static const std::vector<Owner> empty;
    const auto it = map.find(key);
    return it == map.end() ? empty : it->second;
}
std::map<unsigned, Grid> activation_grids(const std::map<std::string, Bytes> &main, const Cancel &cancel) {
    std::map<unsigned, Grid> grids;
    for (const auto &[file, bytes] : main) {
        cancellation(cancel);
        Flat f{bytes};
        const auto top = f.table(f.at<unsigned>(0));
        require(top.size() > 3 && top[0] && f.at<unsigned>(top[0]) == 100,
                "Unsupported dynamic activation schema");
        for (auto p : f.vector(top[3])) {
            auto fields = f.table(p);
            require(!fields.empty() && fields[0], "Missing activation grid id");
            const auto id = f.at<unsigned>(fields[0]);
            require(grids.emplace(id, Grid{f, file, id, std::move(fields)}).second,
                    "Duplicate dynamic activation grid");
        }
    }
    return grids;
}
ResourceOwnership resource_ownership(const std::map<unsigned, Grid> &grids, const Cancel &cancel) {
    ResourceOwnership result;
    for (const auto &[gid, g] : grids) {
        cancellation(cancel);
        auto [p, n] = g.array(33, 84);
        for (unsigned i = 0; i < n; ++i) {
            const auto comps = group(g.f, p + 84 * i + 8);
            if (comps.first.invalid || comps.first.type != 1 || comps.count > 1000000)
                continue;
            const auto owner = grids.find(comps.first.grid);
            if (owner == grids.end()) continue;
            for (unsigned k = 0; k < comps.count; ++k) {
                const auto x = index(owner->second.f, owner->second.element(5, 16, comps.first.index + k));
                if (!x.invalid && x.type == 30)
                    result.resource_roots[{x.grid, x.index}].push_back({gid, i});
            }
        }
        std::tie(p, n) = g.array(32, 132);
        for (unsigned i = 0; i < n; ++i) {
            const auto res = group(g.f, p + 132 * i);
            if (res.first.invalid || res.first.type != 10 || res.count > 1000000) continue;
            for (unsigned k = 0; k < res.count; ++k)
                result.group_resources[{res.first.grid, res.first.index + k}].push_back({gid, i});
        }
    }
    return result;
}
void evaluate_activation(const std::map<unsigned, Grid> &grids, const ResourceOwnership &ownership,
                         const std::vector<Owner> &owners, Json &provenance, Json &activation) {
    if (owners.size() == 1) {
        auto rg = owners[0];
        const auto &rgg = grids.at(rg.grid);
        auto rp = rgg.element(12, 88, rg.index);
        provenance["resource_state_grid"] = rg.grid;
        provenance["resource_state_index"] = rg.index;
        const auto &resources = owner_list(ownership.group_resources, {rg.grid, rg.index});
        if (resources.size() == 1) {
            auto rc = resources[0];
            provenance["resource_comp_grid"] = rc.grid;
            provenance["resource_comp_index"] = rc.index;
            const auto &roots = owner_list(ownership.resource_roots, {rc.grid, rc.index});
            if (roots.size() == 1) {
                auto root = roots[0];
                const auto &rootg = grids.at(root.grid);
                auto rt = rootg.element(33, 84, root.index);
                auto root_type = rootg.f.at<unsigned>(rt);
                provenance["root_grid"] = root.grid;
                provenance["root_index"] = root.index;
                provenance["root_type"] = root_type;
                bool supported =
                    rgg.f.at<unsigned>(rp + 24) == 0 && rgg.f.at<unsigned>(rp + 28) == 0 &&
                    rgg.f.at<std::int32_t>(rp + 36) == -1 && rootg.f.at<unsigned>(rt + 4) == 0 &&
                    default_visible(grids, rgg.f, rp + 40) &&
                    default_visible(grids, rootg.f, rt + 36);
                const auto &rcg = grids.at(rc.grid);
                if (rcg.f.at<std::uint8_t>(rcg.element(32, 132, rc.index) + 124) != 0)
                    supported = false; // SkipLoadUnload requires external ownership.
                // The client's selected root/control system can evaluate
                // conditions we cannot statically decode. Its decision only
                // selects this geometry when all resource-group constraints
                // above have been established independently.
                bool default_resource_group = supported;
                Json predicates = Json::array(), unsupported = Json::array();
                std::optional<std::int32_t> script_default;
                unsigned script_controls = 0, id_components = 0;
                auto comps = group(rootg.f, rt + 8);
                const auto &cg = grids.at(comps.first.grid);
                for (unsigned k = 0; k < comps.count; ++k) {
                    auto x = index(cg.f, cg.element(5, 16, comps.first.index + k));
                    if (x.invalid)
                        continue;
                    if (x.type == 15)
                        ++id_components; // Include unresolved ID owners in ambiguity checks.
                    if (x.type == 35) {
                        // ModelState selects internal geometry even if its data
                        // grid is unavailable. Root load alone cannot select it.
                        default_resource_group = false;
                        unsupported.push_back("model_state_geometry");
                    }
                    auto it = grids.find(x.grid);
                    if (it == grids.end()) {
                        supported = false;
                        continue;
                    }
                    const auto &v = it->second;
                    if (x.type == 15) {
                        provenance["root_id"] = v.f.at<std::uint64_t>(v.element(17, 16, x.index));
                    } else if (x.type == 29) {
                        // FBDynamicSceneScriptControlComp: field 31, stride 4.
                        // GetCompDefaultOn tests DefaultLoad == 1. This is an
                        // authored fallback, never proof of the current script
                        // state; the live reader must resolve the root identity.
                        script_default = v.f.at<std::int32_t>(v.element(31, 4, x.index));
                        ++script_controls;
                    } else if (x.type == 30) { /* ownership already established */
                    } else if (x.type == 51) {
                        auto mp = v.element(52, 48, x.index);
                        auto op = comparison(v.f.at<unsigned>(mp + 8));
                        bool plain = v.f.at<std::uint8_t>(mp + 4) != 0 && op;
                        for (unsigned j = 0; j < 4; ++j)
                            plain &= v.f.at<std::int32_t>(mp + 24 + 4 * j) == -1;
                        if (!plain) {
                            supported = false;
                            unsupported.push_back("map_var_variant");
                        }
                        predicates.push_back({{"kind", "map_var"},
                                              {"map_id_key", v.f.at<std::int32_t>(mp + 40)},
                                              {"key", v.f.at<std::int32_t>(mp)},
                                              {"compare", op ? op : "unsupported"},
                                              {"value", v.f.at<std::int64_t>(mp + 16)},
                                              {"control_load", v.f.at<std::uint8_t>(mp + 4) != 0}});
                    } else if (x.type == 54) {
                        auto ap = v.element(54, 32, x.index);
                        auto conditions = group(v.f, ap);
                        if (!conditions.first.invalid && conditions.count) {
                            supported = false;
                            unsupported.push_back("activity_control");
                        }
                    } else {
                        supported = false;
                        unsupported.push_back(x.type);
                    }
                }
                if (script_controls) {
                    if (script_controls != 1 || id_components != 1 ||
                        provenance.value("root_id", std::uint64_t(0)) == 0) {
                        supported = false;
                        unsupported.push_back("script_control_identity");
                    } else {
                        predicates.push_back({{"kind", "script_control"},
                                              {"logic_id", provenance.at("root_id")},
                                              {"default_load", *script_default == 1},
                                              {"default_load_value", *script_default}});
                    }
                }
                // These enum values are verified from the client schema:
                // 7 PureResourceEntity, 15 ResourceWithIdControlByScript,
                // 38 ResourceWithIdControlByMapVar, 41 ResourceWithIdNoControl.
                // Other root types can carry behavior outside their listed components.
                if (root_type != 7 && root_type != 15 && root_type != 38 && root_type != 41) {
                    supported = false;
                    unsupported.push_back("root_type");
                }
                if (root_type == 38 && predicates.empty())
                    supported = false;
                if (root_type == 15 && script_controls != 1) {
                    supported = false;
                    unsupported.push_back("missing_script_control");
                }
                if (supported)
                    for (auto &predicate : predicates)
                        if (predicate.value("kind", "") == "script_control")
                            // The resident script value can survive grid unload.
                            // This scope proves there are no unresolved activity,
                            // scene/logic variant, visibility or ownership gates.
                            predicate["runtime_scope"] = "default-resource-no-activity";
                activation = {
                    {"kind", supported ? (predicates.empty() ? "always" : "all") : "unknown"},
                    {"predicates", predicates},
                    {"unsupported", unsupported},
                    {"scene_state", rgg.f.at<unsigned>(rp + 24)},
                    {"logic_state", rgg.f.at<unsigned>(rp + 28)},
                    {"level_num", rgg.f.at<unsigned>(rp + 32)}};
                if (default_resource_group && id_components == 1 &&
                    provenance.value("root_id", std::uint64_t(0)) != 0)
                    activation["root_control"] = {{"kind", "resource_control"},
                                                  {"logic_id", provenance.at("root_id")},
                                                  {"runtime_scope", "default-resource-group"}};
                if (!supported)
                    activation["reason"] = "unsupported loading predicate";
            }
        }
    }
}
} // namespace

bool intersects_level_grids(Point low,Point high,const std::set<Coord> &cells) {
    require(std::isfinite(low.x) && std::isfinite(low.z) && std::isfinite(high.x) && std::isfinite(high.z) &&
            low.x<=high.x && low.z<=high.z,"Invalid dynamic world bounds");
    for(auto [x,z]:cells)
        if(double(high.x)>=double(x)*128 && double(low.x)<=double(x+1)*128 &&
           double(high.z)>=double(z)*128 && double(low.z)<=double(z+1)*128)return true;
    return false;
}
std::set<DynamicChunkKey> dynamic_chunks_for_grids(const std::map<std::string,Bytes> &main,
    const std::set<Coord> &cells,Json &diagnostics,const Cancel &cancel) {
    require(!cells.empty(),"Missing authored level spatial grids");
    std::set<DynamicChunkKey> selected,all;
    size_t rows=0,unbounded=0;
    for(const auto &[file,bytes]:main) {
        cancellation(cancel);Flat f{bytes};const auto top=f.table(f.at<unsigned>(0));
        require(top.size()>3 && top[0] && f.at<unsigned>(top[0])==100,"Unsupported dynamic spatial schema");
        for(auto table:f.vector(top[3])) {
            Grid g{f,file,0,f.table(table)};auto [p,n]=g.array(9,36);
            for(unsigned i=0;i<n;++i) {
                auto at=p+36*i;DynamicChunkKey key{f.at<unsigned>(at+32),f.at<unsigned>(at)};
                all.insert(key);++rows;
                Point center{f.at<float>(at+8),f.at<float>(at+12),f.at<float>(at+16)};
                const auto radius=f.at<float>(at+20);
                // Invalid/incomplete visibility data cannot justify omission.
                // The physical mesh bounds provide the final spatial filter.
                if(!std::isfinite(center.x) || !std::isfinite(center.z) || !std::isfinite(radius) || radius<=0) {
                    selected.insert(key);++unbounded;continue;
                }
                if(intersects_level_grids({center.x-radius,0,center.z-radius},
                                           {center.x+radius,0,center.z+radius},cells))selected.insert(key);
            }
        }
    }
    diagnostics={{"method","authored-ECS-SceneIndex-and-visibility-bound-to-LevelConfig-grids"},
        {"physical_bounds_filter_required",true},{"cell_world_size",128},{"height_clipped",false},
        {"ecs_rows",rows},{"all_chunks",all.size()},{"candidate_chunks",selected.size()},
        {"unbounded_rows_included",unbounded}};
    return selected;
}
std::map<std::string, Json> dynamic_activation(std::string_view scene,
                                               const std::map<std::string, Bytes> &decoded_main, View init,
                                               std::uint32_t chunk, std::uint32_t scene_index,
                                               const Cancel &cancel) {
    std::map<std::string, Json> result;
    Flat in{init};
    auto top = in.table(in.at<std::uint32_t>(0));
    require(top.size() > 7 && top[7], "Missing activation ECS blobs");
    // ECS blobs are structure-of-arrays. A component descriptor is
    // {uint16 id,uint16 element_size,uint32 alignment/flags}. Component 21 is
    // the fixed 64-byte debug name also serialized on the individual row.
    auto blobs = in.vector(top[7]);
    std::map<unsigned, std::vector<std::string>> names;
    for (unsigned bi = 0; bi < blobs.size(); ++bi) {
        cancellation(cancel);
        auto t = in.table(blobs[bi]);
        require(t.size() > 4 && t[1] && t[3] && t[4], "Invalid activation ECS blob");
        auto count = checked_size(in.at<unsigned>(t[1]), 1000000);
        auto q = in.ref(t[3]);
        auto n = checked_size(in.at<unsigned>(q), 128);
        auto wrapper = in.table(in.ref(t[4]));
        auto raw = in.ref(wrapper.at(0));
        auto bytes = slice(in.b, raw + 4, in.at<unsigned>(raw));
        size_t offset = 0;
        for (size_t k = 0; k < n; ++k) {
            auto packed = in.at<unsigned>(q + 4 + 8 * k);
            auto id = packed & 65535u, size = packed >> 16;
            auto length = checked_size(std::uint64_t(size) * count);
            auto part = slice(bytes, offset, length);
            if (id == 21 && size == 64) {
                for (size_t e = 0; e < count; ++e) {
                    Cursor r(part.subspan(e * 64, 64));
                    auto name = r.cstr(63);
                    if (name.empty())
                        continue;
                    names[bi].push_back(name);
                    result[name] = {{"resource_group", (std::uint64_t(chunk) << 32) | bi},
                                    {"activation", unknown("unresolved resource owner")},
                                    {"provenance",
                                     {{"ecs_chunk", chunk},
                                      {"ecs_scene_index",scene_index},
                                      {"ecs_blob", bi},
                                      {"ecs_local_index", e},
                                      {"scene", std::string(scene)}}}};
                    result[name]["activation"]["ecs_scene_index"]=scene_index;
                }
            }
            offset += length;
        }
    }
    const auto grids = activation_grids(decoded_main, cancel);
    const auto ownership = resource_ownership(grids, cancel);
    // Reverse indexes preserve every authored owner. Multiple owners are not
    // silently merged, because their state predicates may be alternatives.
    OwnershipMap ecs_groups;
    std::map<unsigned, unsigned> ecs_locations;
    for (const auto &[gid, g] : grids) {
        auto [p, n] = g.array(9, 36);
        for (unsigned i = 0; i < n; ++i)
            if (g.f.at<unsigned>(p + 36 * i) == chunk &&
                g.f.at<unsigned>(p + 36 * i + 32) == scene_index)
                ++ecs_locations[g.f.at<unsigned>(p + 36 * i + 4)];
    }
    for (const auto &[gid, g] : grids) {
        cancellation(cancel);
        auto [p, n] = g.array(12, 88);
        for (unsigned i = 0; i < n; ++i) {
            auto res = group(g.f, p + 88 * i);
            if (res.first.invalid || res.first.type != 7 || res.count > 1000000)
                continue;
            for (unsigned k = 0; k < res.count; ++k)
                ecs_groups[{res.first.grid, res.first.index + k}].push_back({gid, i});
        }
    }
    for (const auto &[gid, g] : grids) {
        auto [p, n] = g.array(9, 36);
        for (unsigned ei = 0; ei < n; ++ei) {
            auto at = p + 36 * ei;
            if (g.f.at<unsigned>(at) != chunk || g.f.at<unsigned>(at + 32) != scene_index)
                continue;
            auto bi = g.f.at<unsigned>(at + 4);
            auto found = names.find(bi);
            if (found == names.end())
                continue;
            // A duplicated blob reference can have alternate controllers. Until
            // that union is decoded, none of its individual owners proves load.
            if (ecs_locations[bi] != 1)
                continue;
            cancellation(cancel);
            Json provenance = {{"ecs_grid", gid}, {"ecs_index", ei}, {"main_file", g.file}};
            Json activation = unknown("missing or ambiguous activation owner");
            const auto &owners = ecs_groups[{gid, ei}];
            evaluate_activation(grids, ownership, owners, provenance, activation);
            for (const auto &name : found->second) {
                activation["ecs_scene_index"]=scene_index;
                result[name]["activation"] = activation;
                result[name]["provenance"].update(provenance);
            }
        }
    }
    return result;
}

Json dynamic_prefab_support_models(std::string_view scene,
                                  const std::map<std::string, Bytes> &decoded_main,
                                  const std::set<Coord> *level_grids, Json &diagnostics,
                                  const Cancel &cancel) {
    if (level_grids) require(!level_grids->empty(), "Missing prefab support level spatial grids");
    const auto grids = activation_grids(decoded_main, cancel);
    const auto ownership = resource_ownership(grids, cancel);
    OwnershipMap model_groups;
    for (const auto &[gid, g] : grids) {
        cancellation(cancel);
        const auto [p, n] = g.array(12, 88);
        for (unsigned i = 0; i < n; ++i) {
            const auto models = group(g.f, p + 88 * i);
            if (models.first.invalid || models.first.type != 5 || models.count > 1000000) continue;
            for (unsigned k = 0; k < models.count; ++k)
                model_groups[{models.first.grid, models.first.index + k}].push_back({gid, i});
        }
    }
    diagnostics = {{"models", 0}, {"candidates", 0}, {"outside_scope", 0}, {"unbounded", 0},
                   {"ambiguous_owners", 0}, {"unresolved_activation", 0}, {"invalid_models", 0},
                   {"scope_method", "authored-model-visibility-conservative-XZ-broadphase"},
                   {"physical_bounds_filter_required", true}, {"height_clipped", false}};
    auto increment = [&](const char *key) { diagnostics[key] = diagnostics.at(key).get<size_t>() + 1; };
    Json result = Json::array();
    for (const auto &[key, owners] : model_groups) {
        cancellation(cancel);
        increment("models");
        try {
            const auto &g = grids.at(key.first);
            const auto p = g.element(7, 104, key.second);
            auto point = [&](size_t at) {
                return Point{g.f.at<float>(at), g.f.at<float>(at + 4), g.f.at<float>(at + 8)};
            };
            auto valid = [](Point v) {
                return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) &&
                       std::abs(v.x) < 1e6f && std::abs(v.y) < 1e6f && std::abs(v.z) < 1e6f;
            };
            auto xyz = [](Point v) { return Json::array({v.x, v.y, v.z}); };
            const auto position = point(p + 16), rotation = point(p + 28), scale = point(p + 40);
            require(valid(position) && valid(rotation) && valid(scale) && scale.x > 0 && scale.y > 0 &&
                    scale.z > 0 && scale.x <= 100 && scale.y <= 100 && scale.z <= 100,
                    "Invalid authored prefab support transform");
            const auto path_hash = g.f.at<std::uint64_t>(p + 64);
            require(path_hash != 0, "Missing authored prefab support path");
            const auto center = point(p + 72);
            const auto radius = g.f.at<float>(p + 84);
            const bool bounded = valid(center) && std::isfinite(radius) && radius > 0;
            // BaseRadius is a visibility bound, not a physical collider radius.
            // max(1, raw) also covers a squared-radius representation; only the
            // decoded physical body supplies the final LevelConfig-grid test.
            if (bounded && level_grids) {
                const auto conservative_radius = std::max(1.f, radius);
                if (!intersects_level_grids({center.x - conservative_radius, 0, center.z - conservative_radius},
                                            {center.x + conservative_radius, 0, center.z + conservative_radius},
                                            *level_grids)) {
                    increment("outside_scope");
                    continue;
                }
            }
            if (!bounded) increment("unbounded");
            Json provenance = {{"scene", std::string(scene)}, {"source_kind", "dynamic-prefab-model"},
                               {"main_file", g.file}, {"model_grid", key.first}, {"model_index", key.second},
                               {"model_guid", Json::array({g.f.at<std::uint64_t>(p),
                                                           g.f.at<std::uint64_t>(p + 8)})},
                               {"resource_owner_count", owners.size()},
                               {"visibility_bound_known", bounded},
                               {"physical_bounds_filter_required", true}};
            if (bounded) provenance["visibility_bound"] = {{"center", xyz(center)}, {"base_radius", radius}};
            Json activation = unknown("missing or ambiguous activation owner");
            evaluate_activation(grids, ownership, owners, provenance, activation);
            if (owners.size() != 1) increment("ambiguous_owners");
            // Keep unsupported state/ownership records observable, but never
            // issue an enabling root predicate for ambiguous internal shapes.
            if (activation.value("kind", "") == "unknown" && !activation.contains("root_control"))
                increment("unresolved_activation");
            // A tagged digest separates this identity from legacy ECS chunk/blob
            // resource groups. All models of one authored resource group share it.
            std::uint64_t resource_group = 14695981039346656037ULL;
            auto byte = [&](std::uint8_t v) { resource_group = (resource_group ^ v) * 1099511628211ULL; };
            for (unsigned char c : std::string_view("prefab-resource-group")) byte(c);
            byte(0);
            for (unsigned char c : scene) byte(c);
            byte(0);
            if (owners.size() == 1)
                for (auto v : {owners.front().grid, owners.front().index})
                    for (unsigned k = 0; k < 4; ++k) byte(std::uint8_t(v >> (8 * k)));
            else resource_group = 0;
            result.push_back({{"grid", key.first}, {"index", key.second}, {"position", xyz(position)},
                              {"rotation", xyz(rotation)}, {"scale", xyz(scale)}, {"path_hash", path_hash},
                              {"resource_group", resource_group}, {"activation", std::move(activation)},
                              {"provenance", std::move(provenance)}});
            increment("candidates");
        } catch (const std::exception &e) {
            cancellation(cancel);
            increment("invalid_models");
            diagnostics["last_model_error"] = e.what();
        }
    }
    return result;
}
} // namespace endfield_map::assets
