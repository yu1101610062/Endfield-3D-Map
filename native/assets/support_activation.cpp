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
    std::map<unsigned, Grid> grids;
    for (const auto &[file, bytes] : decoded_main) {
        cancellation(cancel);
        Flat f{bytes};
        auto t = f.table(f.at<unsigned>(0));
        require(t.size() > 3 && t[0] && f.at<unsigned>(t[0]) == 100, "Unsupported dynamic activation schema");
        for (auto p : f.vector(t[3])) {
            auto fields = f.table(p);
            require(!fields.empty() && fields[0], "Missing activation grid id");
            auto id = f.at<unsigned>(fields[0]);
            require(grids.emplace(id, Grid{f, file, id, std::move(fields)}).second,
                    "Duplicate dynamic activation grid");
        }
    }
    // Reverse indexes preserve every authored owner. Multiple owners are not
    // silently merged, because their state predicates may be alternatives.
    std::map<Key, std::vector<Owner>> resource_roots, group_resources, ecs_groups;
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
        auto [p, n] = g.array(33, 84);
        for (unsigned i = 0; i < n; ++i) {
            auto comps = group(g.f, p + 84 * i + 8);
            if (comps.first.invalid || comps.first.type != 1 || comps.count > 1000000)
                continue;
            auto owner = grids.find(comps.first.grid);
            if (owner == grids.end())
                continue;
            for (unsigned k = 0; k < comps.count; ++k) {
                auto x = index(owner->second.f, owner->second.element(5, 16, comps.first.index + k));
                if (!x.invalid && x.type == 30)
                    resource_roots[{x.grid, x.index}].push_back({gid, i});
            }
        }
        std::tie(p, n) = g.array(32, 132);
        for (unsigned i = 0; i < n; ++i) {
            auto res = group(g.f, p + 132 * i);
            if (res.first.invalid || res.first.type != 10 || res.count > 1000000)
                continue;
            for (unsigned k = 0; k < res.count; ++k)
                group_resources[{res.first.grid, res.first.index + k}].push_back({gid, i});
        }
        std::tie(p, n) = g.array(12, 88);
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
            if (owners.size() == 1) {
                auto rg = owners[0];
                const auto &rgg = grids.at(rg.grid);
                auto rp = rgg.element(12, 88, rg.index);
                provenance["resource_state_grid"] = rg.grid;
                provenance["resource_state_index"] = rg.index;
                const auto &resources = group_resources[{rg.grid, rg.index}];
                if (resources.size() == 1) {
                    auto rc = resources[0];
                    provenance["resource_comp_grid"] = rc.grid;
                    provenance["resource_comp_index"] = rc.index;
                    const auto &roots = resource_roots[{rc.grid, rc.index}];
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
                        Json predicates = Json::array(), unsupported = Json::array();
                        auto comps = group(rootg.f, rt + 8);
                        const auto &cg = grids.at(comps.first.grid);
                        for (unsigned k = 0; k < comps.count; ++k) {
                            auto x = index(cg.f, cg.element(5, 16, comps.first.index + k));
                            if (x.invalid)
                                continue;
                            auto it = grids.find(x.grid);
                            if (it == grids.end()) {
                                supported = false;
                                continue;
                            }
                            const auto &v = it->second;
                            if (x.type == 15)
                                provenance["root_id"] = v.f.at<std::uint64_t>(v.element(17, 16, x.index));
                            else if (x.type == 30) { /* ownership already established */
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
                        // These enum values are verified from the client schema:
                        // 7 PureResourceEntity, 38 ResourceWithIdControlByMapVar,
                        // 41 ResourceWithIdNoControl.
                        // Other root types can carry behavior outside their listed components.
                        if (root_type != 7 && root_type != 38 && root_type != 41) {
                            supported = false;
                            unsupported.push_back("root_type");
                        }
                        if (root_type == 38 && predicates.empty())
                            supported = false;
                        activation = {
                            {"kind", supported ? (predicates.empty() ? "always" : "all") : "unknown"},
                            {"predicates", predicates},
                            {"unsupported", unsupported},
                            {"scene_state", rgg.f.at<unsigned>(rp + 24)},
                            {"logic_state", rgg.f.at<unsigned>(rp + 28)},
                            {"level_num", rgg.f.at<unsigned>(rp + 32)}};
                        if (!supported)
                            activation["reason"] = "unsupported loading predicate";
                    }
                }
            }
            for (const auto &name : found->second) {
                activation["ecs_scene_index"]=scene_index;
                result[name]["activation"] = activation;
                result[name]["provenance"].update(provenance);
            }
        }
    }
    return result;
}
} // namespace endfield_map::assets
