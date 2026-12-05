#include "scene.hpp"
#include "connections.hpp"
#include "collision.hpp"
#include "supports.hpp"
#include "support_activation.hpp"
#include "prefab_supports.hpp"
#include "effects.hpp"
#include <regex>
#include <cmath>
#include <numeric>
#include <chrono>

namespace endfield_map::assets {
namespace {
constexpr auto ui_dir = "Data/Json/UILevelMapLoadConfig/";
constexpr auto level_dir = "Data/Json/LevelConfig/";
constexpr auto map_config_dir = "Data/Json/MapConfig/";
constexpr auto manifest_path = "Data/Bundles/Windows/manifest.hgmmap";
constexpr auto gameplay = "Data/Json/GameplayConfig/";
int floor_div(int x, int n) {
    int q = x / n;
    return q - (x < 0 && x % n != 0);
}
Point read_point(const Json &j) {
    Point p{j.at("x"), j.at("y"), j.at("z")};
    require(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z), "Nonfinite map coordinate");
    return p;
}
Level level_info(View bytes) {
    require(bytes.size() >= 37 && bytes[0] == 0x12 && bytes[1] == 3 && bytes[28] <= 1,
            "Unsupported LevelConfig layout");
    Cursor r(bytes);
    r.seek(29);
    auto paths = checked_size(r.get<std::uint32_t>(), 1000000);
    r.skip(paths * 8);
    const auto n = checked_size(r.get<std::uint32_t>(), 1000000);
    Level out{true, bytes[28] != 0, {}};
    for (size_t i = 0; i < n; ++i) {
        int x = r.get<int>(), z = r.get<int>();
        require(out.grids.emplace(x, z).second, "Duplicate level grid");
    }
    return out;
}
void tile_geometry(View bytes, Point origin, Geometry &out) {
    Cursor r(bytes);
    require(r.get<unsigned>() == 0x444e4156 && r.get<int>() == 16, "Unsupported navigation tile");
    r.skip(8);
    require(r.get<int>() == 0, "Unsupported navigation layer");
    auto n = checked_size(r.get<unsigned>(), 1000000), nv = checked_size(r.get<unsigned>(), 1000000),
         nd = checked_size(r.get<unsigned>(), 1000000);
    auto extra = checked_size(r.get<unsigned>(), 1000000), nt = checked_size(r.get<unsigned>(), 1000000),
         nodes = checked_size(r.get<unsigned>(), 1000000);
    r.skip(28);
    require(n == nd && bytes.size() == 72 + nv * 12 + n * 32 + nd * 12 + extra * 12 + nt * 8 + nodes * 16,
            "Invalid navigation tile length");
    auto points = [&](Cursor &c, size_t count) {
        std::vector<Point> v;
        v.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            Point p{c.get<float>() + origin.x, c.get<float>() + origin.y, c.get<float>() + origin.z};
            require(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z),
                    "Nonfinite navigation vertex");
            v.push_back(p);
        }
        return v;
    };
    auto corners = points(r, nv);
    const auto poly_at = r.pos;
    auto detail_at = poly_at + n * 32;
    Cursor e(bytes);
    e.seek(detail_at + nd * 12);
    auto extras = points(e, extra);
    auto tri_at = e.pos;
    const auto base_face = static_cast<std::int32_t>(out.faces.size());
    for (size_t i = 0; i < n; ++i) {
        r.seek(poly_at + i * 32);
        std::array<unsigned short, 12> idx;
        for (auto &x : idx)
            x = r.get<unsigned short>();
        auto mask = r.get<unsigned>(), flags = r.get<unsigned>();
        auto count = flags & 255, area = flags >> 8;
        require(count >= 3 && count <= 6 && area < 32 && mask == (1u << area), "Invalid navigation polygon");
        Face face;
        face.area = area;
        for (unsigned j = 0; j < count; ++j) {
            require(idx[j] < corners.size(), "Invalid navigation vertex index");
            face.points.push_back(corners[idx[j]]);
            auto neighbour = idx[j + 6];
            require(!neighbour || neighbour >= 0x8000 || neighbour <= n, "Invalid navigation neighbour");
            face.neighbours[j] = !neighbour            ? -1
                                 : neighbour >= 0x8000 ? -2 - (neighbour & 7)
                                                       : base_face + neighbour - 1;
        }
        r.seek(detail_at + i * 12);
        auto vb = r.get<unsigned>(), tb = r.get<unsigned>();
        auto xn = r.get<unsigned short>(), tn = r.get<unsigned short>();
        require(vb <= extra && xn <= extra - vb && tb <= nt && tn <= nt - tb && tn,
                "Invalid navigation detail bounds");
        auto verts = face.points;
        verts.insert(verts.end(), extras.begin() + vb, extras.begin() + vb + xn);
        r.seek(tri_at + tb * 8);
        for (unsigned j = 0; j < tn; ++j) {
            for (int k = 0; k < 3; ++k) {
                auto ix = r.get<unsigned short>();
                require(ix < verts.size(), "Invalid navigation triangle index");
                out.triangles.push_back(verts[ix]);
            }
            r.skip(2);
            out.triangle_faces.push_back(unsigned(out.faces.size()));
        }
        out.faces.push_back(std::move(face));
    }
}
void append_geometry(Geometry &dest, Geometry &&source) {
    const auto first = unsigned(dest.faces.size());
    for (auto f : source.triangle_faces)
        dest.triangle_faces.push_back(f + first);
    for (auto &face : source.faces)
        for (auto &n : face.neighbours)
            if (n >= 0)
                n += static_cast<int>(first);
    dest.faces.insert(dest.faces.end(), std::make_move_iterator(source.faces.begin()),
                      std::make_move_iterator(source.faces.end()));
    dest.triangles.insert(dest.triangles.end(), source.triangles.begin(), source.triangles.end());
    dest.chunks += source.chunks;
    dest.tiles += source.tiles;
}
} // namespace
Geometry navigation_tiles(const Json &tree) {
    Geometry result;
    for (const auto &tile : tree.at("m_NavMeshTiles")) {
        const auto &bytes = tile.at("m_MeshData");
        require(bytes.is_binary(), "Invalid navigation tile bytes");
        tile_geometry(bytes.get_binary(), {}, result);
        ++result.tiles;
    }
    result.chunks = 1;
    return result;
}
std::vector<NavigationFace> navigation_faces(const Geometry &g) {
    std::vector<NavigationFace> result;
    result.reserve(g.faces.size());
    for (const auto &f : g.faces) {
        require(f.points.size() >= 3 && f.points.size() <= 6, "Invalid navigation polygon size");
        NavigationFace n;
        n.count = static_cast<unsigned>(f.points.size());
        n.area = f.area;
        n.neighbours = f.neighbours;
        std::copy(f.points.begin(), f.points.end(), n.points.begin());
        result.push_back(n);
    }
    return result;
}
Json plan_rectangles(const Json &config, int tier) {
    for (auto [prefix, key] : {std::pair{"h_", "highChunks"}, {"m_", "mediumChunks"}, {"l_", "lowChunks"}}) {
        Json result = Json::object();
        if (tier < 0)
            result = config.value(key, Json::object());
        else {
            auto rows = config.value("tierInfos", Json::object());
            for (auto &[name, row] : rows.items())
                if (name.starts_with(prefix) && row.value("tierId", -1) == tier)
                    result[name] = row;
        }
        if (!result.empty())
            return result;
    }
    return Json::object();
}
void Installation::manifest(View payload) {
    // The current manifest expands to 160 MB. This one catalog has a separate
    // bounded budget; individual archives and scene messages remain capped.
    auto raw = brotli_decode(payload, 256u * 1024 * 1024);
    Cursor r(raw);
    require(r.get<unsigned>() == 0xff11ff11, "Unknown manifest magic");
    auto chars = checked_size(r.get<unsigned>(), 1000000);
    r.skip(chars * 2);
    require(r.get<unsigned>() == 0xf1f2f3f4, "Unknown manifest layout");
    for (int i = 0; i < 2; ++i) {
        auto n = checked_size(r.get<unsigned>(), 1000000);
        r.skip(n * 2);
    }
    std::array<View, 4> sections;
    for (auto &s : sections) {
        auto n = r.get<unsigned>();
        s = r.take(n);
    }
    Cursor b(sections[2]);
    const auto bundles = b.get<unsigned>();
    require(bundles && ((b.data.size() - 4) % bundles == 0), "Invalid manifest bundles");
    auto bs = (b.data.size() - 4) / bundles;
    auto text_at = [&](unsigned off, bool compressed) {
        Cursor s(sections[3]);
        s.seek(off);
        auto n = s.get<unsigned>();
        auto bytes = s.take(n);
        if (compressed) {
            auto decoded = brotli_decode(bytes);
            return utf16(decoded);
        }
        return utf16(bytes);
    };
    Cursor a(sections[0]);
    const auto count = a.get<unsigned>();
    a.skip(size_t(count) * 8);
    require(count && (a.data.size() - a.pos) % count == 0, "Invalid manifest asset table");
    auto stride = (a.data.size() - a.pos) / count;
    require(stride >= 16, "Invalid manifest row size");
    const std::regex chunk(
        R"(^assets/beyond/dynamicassets/scenes/pc/([^/]+)/navmeshchunks/(?:(\d+(?:_\d+)*)_)?(\d+)_navmeshchunkdata\.asset$)");
    for (size_t i = 0, start = a.pos; i < count; ++i) {
        a.seek(start + i * stride + 8);
        auto path = text_at(a.get<unsigned>(), true);
        auto bundle = a.get<unsigned>();
        bool dynamic = path.ends_with(".prefab") ||
                       path.find("/gamedata/gameplayconfig/movementsetting/") != path.npos ||
                       path.find("/gameplay/ai/navmesh/") != path.npos ||
                       path.find("/gameplay/interactives/postmodels/") != path.npos ||
                       path.find("/gameplay/dynamicdecorations/") != path.npos;
        bool collision = path.find(".fbx##") != path.npos;
        if (path.find("/navmeshchunks/") == path.npos && path.find("/levelmap/") == path.npos && !dynamic &&
            !collision)
            continue;
        require(bundle < bundles, "Invalid manifest bundle index");
        b.seek(4 + bundle * bs + 4);
        auto filename = "Data/Bundles/Windows/" + text_at(b.get<unsigned>(), false);
        if (collision) {
            collision_assets.emplace(path, filename);
            continue;
        }
        if (dynamic) {
            dynamic_navigation_assets.emplace(path, filename);
            if (!dynamic_dependencies.contains(filename)) {
                require(bs >= 20, "Missing manifest dependency layout");
                b.seek(4 + bundle * bs + 16);
                Cursor deps(sections[3]); deps.seek(b.get<unsigned>());
                auto length = checked_size(deps.get<unsigned>(), 4096);
                auto &names = dynamic_dependencies[filename];
                for(size_t n=0;n<length;++n) {
                    auto dependency=deps.get<unsigned>();
                    require(dependency<bundles,"Invalid manifest dependency index");
                    b.seek(4+dependency*bs+4);
                    names.push_back("Data/Bundles/Windows/"+text_at(b.get<unsigned>(),false));
                }
            }
            continue;
        }
        std::smatch match;
        if (std::regex_match(path, match, chunk)) {
            auto id = std::stoull(match[3].str());
            require((id >> 15) < 32768, "Invalid navigation tile ID");
            Coord coord{(int(id & 0x7fff) - 5000) * 64, (int(id >> 15) - 5000) * 64};
            auto &rows = match[2].matched ? partitions[match[1].str()][match[2].str()]
                                          : nav[match[1].str()];
            require(rows.emplace(coord, filename).second, "Duplicate manifest navigation tile");
        } else {
            auto marker = path.find("/levelmap/");
            auto tail = path.substr(marker + 10);
            auto slash = tail.find('/');
            auto category = tail.substr(0, slash);
            if (category == "levelmapchunks" || category == "levelmaptiers" || category == "levelmapmists")
                artwork[{category, std::filesystem::path(path).stem().string()}].push_back({path, filename});
        }
    }
}
Json Installation::table(const std::string &name) {
    auto it = indexes.find("42A8FCA6");
    if (it == indexes.end())
        return Json::object();
    auto path = "Data/TableCfg/" + name + ".bytes";
    auto cat = read_catalog(data, it->second, [&](auto &n) { return n == path; });
    auto f = cat.files.find(path);
    if (f == cat.files.end() || !std::filesystem::is_regular_file(f->second.chunk))
        return Json::object();
    require(cat.version == version, "Installed table version changed");
    return parse_spark(f->second.read()).second;
}
Json Installation::config_json(const std::string &name) {
    auto cat = read_catalog(data, indexes.at("775A31D1"), [&](auto &n) { return n == name; });
    auto it = cat.files.find(name);
    require(cat.version == version, "Installed configuration version changed");
    if (it == cat.files.end())
        return Json::object();
    auto bytes = it->second.read();
    return Json::parse(bytes);
}
void Installation::labels() {
    auto translations = table("I18nTextTable_CN"), descs = table("LevelDescTable"),
         texts = table("TextTable"), maps = table("MapIdTable");
    auto translate = [&](const Json &e) {
        auto id = e.value("id", Json());
        auto key = id.is_string() ? id.get<std::string>() : id.dump();
        return translations.value(key, e.value("text", std::string()));
    };
    for (auto &[key, desc] : descs.items()) {
        auto value = translate(desc.value("showName", Json::object()));
        names[key] = value.empty() ? key : value;
    }
    for (auto &[scene, cfg] : configs.items()) {
        auto tiers = cfg.value("tierNames", Json::object());
        tier_names[scene] = Json::object();
        for (auto &[tier, key] : tiers.items()) {
            auto k = key.get<std::string>();
            auto value = translate(texts.value(k, Json::object()));
            tier_names[scene][tier] = value.empty() ? k : value;
        }
    }
    for (auto &[key, row] : maps.items())
        shared_worlds.insert(key);
}
Installation::Installation(const std::filesystem::path &game, const Cancel &cancel)
    : data(game / L"Endfield_Data"), indexes(catalog_paths(data)) {
    auto cat = read_catalog(data, indexes.at("775A31D1"), [](const auto &n) {
        return ((n.starts_with(level_dir) || n.starts_with(ui_dir) || n.starts_with(map_config_dir) ||
                 n.starts_with("Data/Json/LevelData/") || n.starts_with("Data/Json/LevelScriptData/")) &&
                n.ends_with(".json")) ||
               (n.starts_with("Data/Json/StringPool/StringPool") && n.ends_with(".byte")) ||
               n == "Data/Json/Interactive/InteractiveTable.json" ||
               n.starts_with("Data/Json/Interactive/InteractiveData/") ||
               n.starts_with("Data/Json/Interactive/ModelViewStateControllerData/");
    });
    version = cat.version;
    for (auto &[name, file] : cat.files) {
        cancellation(cancel);
        if(name.starts_with(map_config_dir)) {
            try {
                const auto cfg=Json::parse(file.read());
                auto path=cfg.value("streamingMapConfigPath","");
                std::replace(path.begin(),path.end(),'\\','/');
                const auto slash=path.find('/');
                require(slash!=std::string::npos && slash>0 && path.find("..") == std::string::npos,
                        "Invalid authored dynamic scope path");
                const auto scope=path.substr(0,slash);
                const auto ids=cfg.value("levelStrIds",Json::array());
                require(ids.is_array() && !ids.empty(),"Missing authored scene membership");
                for(const auto &id:ids) {
                    require(id.is_string(),"Invalid authored scene membership");
                    const auto key=id.get<std::string>();
                    Json entry={{"scope",scope},{"shared",cfg.value("isSeamless",false) || ids.size()!=1},
                                {"declared_seamless",cfg.value("isSeamless",false)},
                                {"source",name},{"streaming_path",path}};
                    if(dynamic_scene_scopes.contains(key) && (dynamic_scene_scopes[key].is_null() ||
                        dynamic_scene_scopes[key].value("scope","")!=scope))
                        dynamic_scene_scopes[key]=nullptr;
                    else if(!dynamic_scene_scopes.contains(key))dynamic_scene_scopes[key]=std::move(entry);
                }
            }catch(const std::exception &e) {
                mechanism_warnings.push_back("Dynamic scope configuration: "+name+": "+e.what());
            }
            continue;
        }
        if (!name.starts_with(level_dir) && !name.starts_with(ui_dir)) {
            connection_files.emplace(name, file);
            continue;
        }
        auto scene = std::filesystem::path(name).stem().string();
        auto bytes = file.read();
        if (name.starts_with(level_dir)) {
            try {
                levels[scene] = level_info(bytes);
            } catch (const std::exception &) {
                levels[scene] = {};
            }
        } else if (scene != "LoadListConfig")
            configs[scene] = Json::parse(bytes);
    }
    // Resource scopes can also be shared by non-seamless gameplay instances.
    // A single MapConfig's membership count is not the physical stream scope.
    std::map<std::string,std::set<std::string>> scope_members;
    for(const auto &[scene,binding]:dynamic_scene_scopes.items())
        if(binding.is_object())scope_members[binding.at("scope").get<std::string>()].insert(scene);
    for(auto &[scene,binding]:dynamic_scene_scopes.items())if(binding.is_object()) {
        const auto count=scope_members.at(binding.at("scope").get<std::string>()).size();
        binding["scope_scene_count"]=count;binding["shared"]=count>1;
    }
    auto mc = read_catalog(data, indexes.at("1CDDBF1F"), [](const auto &n) { return n == manifest_path; });
    require(mc.version == version, "Inconsistent resource manifest version");
    manifest(mc.files.at(manifest_path).read());
    std::set<std::string> required;
    for (const auto &[asset, bundle] : dynamic_navigation_assets)
        required.insert(bundle);
    for (const auto &[bundle, dependencies] : dynamic_dependencies)
        required.insert(dependencies.begin(),dependencies.end());
    for (auto &[scene, rows] : nav)
        for (auto &[coord, path] : rows)
            required.insert(path);
    for (auto &[scene, groups] : partitions)
        for (auto &[group, rows] : groups)
            for (auto &[coord, path] : rows)
                required.insert(path);
    for (auto &[scene, cfg] : configs.items()) {
        std::map<std::string, std::set<std::string>> wanted;
        for (auto key : {"lowChunks", "mediumChunks", "highChunks", "tierInfos", "mistInfos"}) {
            auto rows = cfg.value(key, Json::object());
            auto category = std::string(key) == "tierInfos"   ? "levelmaptiers"
                            : std::string(key) == "mistInfos" ? "levelmapmists"
                                                              : "levelmapchunks";
            for (auto &[name, row] : rows.items())
                wanted[category].insert(name);
        }
        for (auto &[category, names_] : wanted)
            for (auto &name : names_) {
                auto it = artwork.find({category, name});
                if (it != artwork.end() && it->second.size() == 1) {
                    auto &pair = it->second[0];
                    scene_artwork[scene][pair.first] = pair.second;
                    required.insert(pair.second);
                }
            }
    }
    for (auto &[group, index] : indexes) {
        cancellation(cancel);
        auto selected = read_catalog(data, index, [&](auto &n) { return required.contains(n); });
        for (auto &[name, file] : selected.files)
            if (std::filesystem::is_regular_file(file.chunk) &&
                (!files.contains(name) || group == "7064D8E2"))
                files[name] = std::move(file);
    }
    labels();
    cancellation(cancel);
    try {
        interactive_scenes = build_mechanisms(config_json(std::string(gameplay) + "LevelBasicInfoTable.json"),
                                            config_json(std::string(gameplay) + "WorldEntityRegistry.json"),
                                            config_json(std::string(gameplay) + "LevelMapMark.json"),
                                            table("TrackMapPointTable"), mechanism_warnings,true);
        mechanism_scenes=interactive_scenes;
        for(auto &[scene,rows]:mechanism_scenes.items())
            rows.erase(std::remove_if(rows.begin(),rows.end(),[](const Json &row){return !row.value("displayable",true);}),rows.end());
        for(auto &[scene,rows]:interactive_scenes.items())
            rows.erase(std::remove_if(rows.begin(),rows.end(),[](const Json &row){return !row.contains("entity_id") && !row.contains("script_id");}),rows.end());
    } catch (const std::exception &e) {
        mechanism_warnings.push_back(std::string("Mechanism data unavailable: ") + e.what());
    }
}
Json Installation::scenes() const {
    Json result = Json::object();
    for (auto &[scene, level] : levels)
        result[scene] = names.value(scene, scene);
    for (auto &[scene, cfg] : configs.items())
        result[scene] = names.value(scene, scene);
    return result;
}
Geometry Installation::navigation(const Chunks &chunks, std::vector<std::string> &warnings,
                                  const Cancel &cancel) {
    Geometry out;
    size_t failed = 0;
    std::string first;
    for (auto &[coord, name] : chunks) {
        cancellation(cancel);
        try {
            auto it = files.find(name);
            require(it != files.end(), "missing installed bundle");
            auto bundle = unpack_vfs(it->second.read());
            auto trees = bundle_objects(bundle, 238);
            require(trees.size() == 1, "Expected one navigation object");
            auto &tree = trees[0];
            auto origin = read_point(tree.at("m_Position"));
            auto rot = tree.at("m_Rotation");
            require(rot["x"] == 0 && rot["y"] == 0 && rot["z"] == 0 && rot["w"] == 1,
                    "Unsupported navigation rotation");
            require(std::abs(origin.x - coord.first - 25.6) < .01 &&
                        std::abs(origin.z - coord.second - 25.6) < .01,
                    "Navigation ID and origin disagree");
            Geometry chunk;
            for (auto &tile : tree.at("m_NavMeshTiles")) {
                const auto &b = tile.at("m_MeshData");
                require(b.is_binary(), "Invalid navigation tile bytes");
                tile_geometry(b.get_binary(), origin, chunk);
                ++chunk.tiles;
            }
            chunk.chunks = 1;
            append_geometry(out, std::move(chunk));
        } catch (const std::exception &e) {
            ++failed;
            if (first.empty())
                first = e.what();
        }
    }
    if (failed)
        warnings.push_back(std::to_string(failed) + " navigation bundles unavailable: " + first);
    return out;
}
Scene Installation::load(const std::string &id, const Cancel &cancel, bool allow_empty_geometry,
                         const navchunks::Selection &selection) {
    auto out = load_base(id, cancel, allow_empty_geometry, selection);
    complete_scene(out, cancel);
    return out;
}
Scene Installation::load_base(const std::string &id, const Cancel &cancel, bool allow_empty_geometry,
                              const navchunks::Selection &selection) {
    const auto started = std::chrono::steady_clock::now();
    require(levels.contains(id) || configs.contains(id), "Unknown installed scene");
    Scene out;
    out.id = id;
    out.version = version;
    out.name = names.value(id, id);
    out.config = configs.value(id, Json::object());
    out.tier_names = tier_names.value(id, Json::object());
    try {
        if (map_regions.is_null())
            map_regions = config_json("Data/Json/GameplayConfig/MapRegionTable.json");
        for (const auto &group : map_regions)
            if (group.is_array())
                for (const auto &region : group)
                    if (region.value("levelId", "") == id && region.value("mapRegionType", 0) == 3)
                        out.floor_regions.push_back(region);
    } catch (const std::exception &e) {
        out.warnings.push_back(std::string("Floor regions unavailable: ") + e.what());
    }
    auto rects = plan_rectangles(out.config);
    std::set<std::string> available;
    for (auto &[path, bundle] : scene_artwork[id])
        if (files.contains(bundle))
            available.insert(std::filesystem::path(path).stem().string());
    out.has_plan = !rects.empty();
    for (auto &[name, row] : rects.items())
        out.has_plan = out.has_plan && available.contains(name);
    auto info = levels.find(id);
    if (info != levels.end() && info->second.valid) {
        auto &level = info->second;
        auto world = level.seamless ? id.substr(0, id.find('_')) : id;
        Chunks owned;
        if (!level.seamless || shared_worlds.contains(world))
            for (auto &[coord, bundle] : nav[world])
                if (level.grids.contains({floor_div(coord.first, 128), floor_div(coord.second, 128)}))
                    owned[coord] = bundle;
        // A protocol tile REPLACES its base tile. Never union mutually exclusive
        // terrain, nor infer a state from coordinates, map names or height.
        {
            std::set<Coord> conditional;
            for (const auto &[protocol, rows] : partitions[world])
                for (const auto &[coord, bundle] : rows)
                    if (level.grids.contains({floor_div(coord.first,128),floor_div(coord.second,128)}))
                        conditional.insert(coord);
            for (const auto &coord : conditional) {
                const auto tile = std::uint64_t(coord.first/64+5000) |
                                  (std::uint64_t(coord.second/64+5000)<<15);
                out.navigation_requests.push_back({world,tile});
                std::map<std::string,std::string> variants;
                for (const auto &[protocol,rows] : partitions[world])
                    if (auto found=rows.find(coord); found!=rows.end()) variants.emplace(protocol,found->second);
                std::optional<std::string> base, selected;
                if (auto found=owned.find(coord); found!=owned.end()) base=found->second;
                if (auto found=selection.find(tile); found!=selection.end()) {
                    require(navchunks::valid_protocol(found->second),"Invalid navigation protocol key");
                    selected=found->second;out.navigation_selection.emplace(*found);
                }
                const auto choice=navchunks::choose_resource(base,variants,selected);
                out.navigation_protocols_ready &= choice.confirmed;
                if (choice.resource) owned[coord]=*choice.resource;
                else owned.erase(coord);
                if (selected && !choice.confirmed)
                    out.warnings.push_back("Selected navigation protocol resource unavailable: " + *selected);
            }
            if (!out.navigation_requests.empty()) out.geometry_kind = "runtime_protocol_tiles";
        }
        out.geometry = navigation(owned, out.warnings, cancel);
    }
    require(allow_empty_geometry || !out.geometry.faces.empty() || out.has_plan || !out.navigation_requests.empty(),
            "No native plan or readable scene-owned geometry");
    if(out.geometry.faces.empty() && !out.has_plan) {
        out.geometry_kind="unavailable";
        out.warnings.push_back("No native plan or readable scene-owned geometry");
    }
    out.mechanisms = mechanism_scenes.value(id, Json::array());
    out.interactives = interactive_scenes.value(id, Json::array());
    out.load_timings_ms["base"] = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - started).count();
    return out;
}
void Installation::complete_scene(Scene &out, const Cancel &cancel) {
    if (out.navigation_ready) return;
    out.connections.clear(); out.supports.clear(); out.effects.clear();
    out.mechanism_graph = Json::object();
    out.support_diagnostics = Json::object(); out.effect_diagnostics = Json::object();
    const auto &id = out.id;
    const auto started = std::chrono::steady_clock::now();
    auto lap = started;
    auto timing = [&](const char *name) {
        const auto now = std::chrono::steady_clock::now();
        out.load_timings_ms[name] = std::chrono::duration<double, std::milli>(now-lap).count();
        lap = now;
    };
    if (interactive_models.is_null())
        interactive_models = config_json("Data/Json/GameplayConfig/ModelTable.json");
    load_connections(
        out, connection_files, cancel, [&](const std::string &asset) { return dynamic_asset(asset, cancel); },
        interactive_models, [&](const std::string &asset, const std::string &external) {
            return dynamic_dependency(asset, external, cancel);
        });
    timing("connections");
    try {
        out.supports = support_patches(id, out.geometry, out.support_diagnostics, cancel);
    } catch (const std::exception &e) {
        cancellation(cancel);
        out.support_diagnostics["complete"] = false;
        out.support_diagnostics["error"] = e.what();
        out.warnings.push_back(std::string("Dynamic support extraction unavailable: ") + e.what());
    }
    timing("supports");
    try {
        static_supports(out, cancel);
    } catch (const std::exception &e) {
        cancellation(cancel);
        out.support_diagnostics["static"]["complete"] = false;
        out.support_diagnostics["static"]["error"] = e.what();
        out.warnings.push_back(std::string("Static standing surface extraction unavailable: ") + e.what());
    }
    timing("static_supports");
    try {
        effect_geometry(out, cancel);
    } catch (const std::exception &e) {
        cancellation(cancel);
        out.effect_diagnostics["complete"] = false;
        out.effect_diagnostics["error"] = e.what();
        out.warnings.push_back(std::string("Effect geometry extraction unavailable: ") + e.what());
    }
    out.warnings.insert(out.warnings.end(), mechanism_warnings.begin(), mechanism_warnings.end());
    timing("effects");
    out.load_timings_ms["navigation_assets"] = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now()-started).count();
    out.navigation_ready = true;
}
void Installation::effect_geometry(Scene &scene, const Cancel &cancel) {
    const auto scope=dynamic_scene_scopes.value(scene.id,Json());
    if (!scope.is_object()) {
        scene.effect_diagnostics = {{"complete", false}, {"reason", "authored dynamic scope unavailable or ambiguous"}};
        return;
    }
    const auto prefix = "Data/DynamicStreaming/PC/Scene/" + scope.at("scope").get<std::string>() + "/fb_main_";
    const std::string hashes = "Data/ExtendData/Main/StringPathHash.bin";
    std::map<std::string, Bytes> main;
    std::optional<FileEntry> paths;
    size_t budget = 0;
    for (const auto &[group, catalog] : indexes) {
        cancellation(cancel);
        auto source = read_catalog(data, catalog, [&](const auto &name) {
            return name == hashes || (name.starts_with(prefix) && name.ends_with(".bytes"));
        });
        if (source.files.empty()) continue;
        require(source.version == version, "Effect geometry catalog version changed");
        for (const auto &[name, file] : source.files) {
            if (name == hashes) { paths = file; continue; }
            if (main.contains(name)) continue;
            auto bytes = file.read();
            budget += bytes.size();
            require(budget <= allocation_limit, "Effect metadata budget exceeded");
            main.emplace(name, std::move(bytes));
        }
    }
    require(paths.has_value(), "Effect model path table is missing");
    Json operations = Json::object();
    try { operations = config_json("Data/Json/GameplayConfig/PaintingScrollConfigTable.json"); }
    catch (const std::exception &e) {
        cancellation(cancel);
        scene.warnings.push_back(std::string("Operation effect configuration unavailable: ") + e.what());
    }
    auto path_bytes = paths->read(256u * 1024 * 1024);
    load_effect_geometry(scene, main, path_bytes, operations,
                         [&](const std::string &path) { return dynamic_asset(path, cancel); }, cancel, connection_files);
    scene.effect_diagnostics["resource_scope"]=scope;
    scene.effect_diagnostics["resolved_scope"]=scope.at("scope");
    scene.effect_diagnostics["main_files"]=main.size();
}
BundleFiles Installation::dynamic_asset(const std::string &asset, const Cancel &cancel) {
    auto key = asset;
    std::transform(key.begin(), key.end(), key.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    auto it = dynamic_navigation_assets.find(key);
    require(it != dynamic_navigation_assets.end(), "Dynamic navigation asset missing from manifest");
    auto file = files.find(it->second);
    require(file != files.end(), "Dynamic navigation bundle not installed");
    cancellation(cancel);
    return unpack_vfs(file->second.read());
}
BundleFiles Installation::dynamic_dependency(const std::string &asset, const std::string &external,
                                              const Cancel &cancel) {
    auto key=asset;
    std::transform(key.begin(),key.end(),key.begin(),[](unsigned char c){return char(std::tolower(c));});
    const auto &owner=dynamic_navigation_assets.at(key);
    auto name=external.substr(external.find_last_of("/\\")+1);
    require(name.starts_with("CAB-") && name.size()==36 &&
                name.find_first_not_of("0123456789abcdefABCDEF-",4)==name.npos,
            "Unsupported external serialized file identity");
    auto cache_key=std::pair{owner,name};
    if(auto cached=dependency_locations.find(cache_key);cached!=dependency_locations.end()) {
        auto bundle=unpack_vfs(files.at(cached->second).read());
        require(bundle.contains(name),"Dependency identity changed");
        return {{name,std::move(bundle.at(name))}};
    }
    std::optional<std::string> found;
    BundleFiles output;
    // Only authored direct dependencies are eligible. Never search unrelated
    // installed bundles or resolve an external mesh by a similar model name.
    for(const auto &path:dynamic_dependencies.at(owner)) {
        cancellation(cancel);
        auto file=files.find(path);
        if(file==files.end()) continue;
        auto bundle=unpack_vfs(file->second.read());
        if(!bundle.contains(name)) continue;
        require(!found,"Ambiguous direct dependency serialized file");
        found=path; output={{name,std::move(bundle.at(name))}};
    }
    require(found.has_value(),"External mesh missing from direct dependencies");
    dependency_locations.emplace(std::move(cache_key),*found);
    return output;
}
std::vector<SupportPatch> Installation::support_patches(const std::string &id, const Geometry &base,
                                                       Json &counts, const Cancel &cancel) {
    counts = {{"generator_revision", support_generator_revision}, {"complete", false}};
    const auto scope=dynamic_scene_scopes.value(id,Json());
    if(!scope.is_object()) {
        counts["reason"] = "authored dynamic scope unavailable or ambiguous";
        return {};
    }
    counts["resource_scope"]=scope;
    counts["resolved_scope"]=scope.at("scope");
    counts["level_keys"]=Json::array();
    PrefabSupportPhysicsPolicy support_physics;
    try {
        support_physics = read_prefab_support_physics_policy(*this, cancel);
        counts["ecs_physics_profile"] = {{"resource_version", support_physics.resource_version},
            {"walkable_layers", support_physics.walkable_layers},
            {"collidable_layers", support_physics.collidable_layers}};
    } catch (const std::exception &e) {
        cancellation(cancel);
        counts["physics_profile_error"] = e.what();
    }
    const std::set<Coord> *scope_grids=nullptr;
    if(scope.value("shared",true)) {
        const auto authored=levels.find(id);
        if(authored==levels.end() || !authored->second.valid || authored->second.grids.empty()) {
            counts["reason"]="shared dynamic scope lacks authored LevelConfig spatial grids";return {};
        }
        scope_grids=&authored->second.grids;
    }
    const auto prefix = "Data/DynamicStreaming/PC/Scene/" + scope.at("scope").get<std::string>() + "/";
    // For a single-scene scope, enumerate actual authored layer keys instead
    // of inventing layer 00 or interpreting a suffix in the scene name.
    const auto init_prefix = prefix + "fb_init_";
    const auto stream_prefix = prefix + "fb_streaming_";
    const auto main_prefix = prefix + "fb_main_";
    const std::string map_config_prefix = "Data/Json/MapConfig/";
    const std::string hashes = "Data/ExtendData/Main/StringPathHash.bin";
    std::map<std::string, FileEntry> sources;
    for (const auto &[group, index] : indexes) {
        cancellation(cancel);
        auto catalog = read_catalog(data, index, [&](const auto &name) {
            return name == hashes || (name.starts_with(map_config_prefix) && name.ends_with(".json")) ||
                                     ((name.starts_with(init_prefix) || name.starts_with(stream_prefix) ||
                                      name.starts_with(main_prefix)) &&
                                      name.ends_with(".bytes"));
        });
        if (catalog.files.empty())
            continue;
        require(catalog.version == version, "Dynamic support catalog version changed");
        for (auto &[name, file] : catalog.files)
            sources.emplace(name, std::move(file));
    }
    struct Instance {
        SupportShape shape;
        std::string chunk, init;
    };
    std::vector<Instance> shapes;
    auto increment = [&](const char *key, size_t n = 1) { counts[key] = counts.value(key, size_t{}) + n; };
    std::map<int, Json> map_configs;
    std::set<int> ambiguous_maps;
    for (auto it = sources.lower_bound(map_config_prefix);
         it != sources.end() && it->first.starts_with(map_config_prefix); ++it) {
        cancellation(cancel);
        try {
            const auto config = Json::parse(it->second.read());
            if (!config.contains("mapId") || !config["mapId"].is_number_integer() ||
                !config.contains("mapIdStr") || !config["mapIdStr"].is_string())
                continue;
            const auto key = config.at("mapId").get<int>();
            const auto name = config.at("mapIdStr").get<std::string>();
            if (key < 0 || name.empty() || name.size() > 128)
                continue;
            auto [old, inserted] = map_configs.emplace(key, config);
            if (!inserted && old->second.at("mapIdStr") != name)
                ambiguous_maps.insert(key);
        } catch (const std::exception &e) {
            increment("unsupported_map_configs");
            counts["last_map_config_error"] = e.what();
        }
    }
    for (auto key : ambiguous_maps)
        map_configs.erase(key);
    counts["map_configs"] = map_configs.size();
    std::map<std::string, Bytes> main_files;
    size_t main_bytes = 0;
    for (auto it = sources.lower_bound(main_prefix);
         it != sources.end() && it->first.starts_with(main_prefix); ++it) {
        cancellation(cancel);
        auto bytes = it->second.read();
        main_bytes += bytes.size();
        require(main_bytes <= allocation_limit, "Dynamic activation metadata budget exceeded");
        main_files.emplace(it->first, std::move(bytes));
    }
    counts["activation_main_files"] = main_files.size();
    std::set<DynamicChunkKey> spatial_chunks;
    if(scope_grids)spatial_chunks=dynamic_chunks_for_grids(main_files,*scope_grids,counts["spatial_scope"],cancel);
    auto decode = [](const FileEntry &file) {
        auto bytes = file.read();
        Cursor r(bytes);
        const auto size = r.get<unsigned>();
        return lz4_decode(r.take(bytes.size() - 4), size, true);
    };
    for (auto it = sources.lower_bound(init_prefix);
         it != sources.end() && it->first.starts_with(init_prefix); ++it) {
        cancellation(cancel);
        const auto layer_end=it->first.find('_',init_prefix.size());
        if(layer_end==std::string::npos)continue;
        const auto layer_key=it->first.substr(init_prefix.size(),layer_end-init_prefix.size());
        require(!layer_key.empty() && layer_key.find_first_not_of("0123456789")==std::string::npos,
                "Invalid authored Dynamic SceneIndex");
        const auto authored_scene_index=std::stoull(layer_key);
        require(authored_scene_index<=std::numeric_limits<std::uint32_t>::max(),"Dynamic SceneIndex overflow");
        auto chunk_text=it->first.substr(layer_end+1);
        require(chunk_text.ends_with(".bytes"),"Invalid dynamic chunk filename");chunk_text.resize(chunk_text.size()-6);
        require(!chunk_text.empty() && chunk_text.find_first_not_of("0123456789")==std::string::npos,
                "Invalid authored Dynamic Chunk");
        const auto chunk=std::stoull(chunk_text);
        require(chunk<=std::numeric_limits<std::uint32_t>::max(),"Dynamic chunk ID overflow");
        if(scope_grids && !spatial_chunks.contains({std::uint32_t(authored_scene_index),std::uint32_t(chunk)})) {
            increment("spatially_unrelated_chunks");continue;
        }
        if(std::find(counts["level_keys"].begin(),counts["level_keys"].end(),Json(layer_key))==counts["level_keys"].end())
            counts["level_keys"].push_back(layer_key);
        const auto stream = stream_prefix + it->first.substr(init_prefix.size());
        auto other = sources.find(stream);
        if (other == sources.end()) {
            increment("missing_chunks");
            continue;
        }
        try {
            auto init_bytes = decode(it->second), stream_bytes = decode(other->second);
            auto rows = support_shapes(init_bytes, stream_bytes, counts, cancel, support_physics);
            std::map<std::string, Json> activation;
            try {
                activation = dynamic_activation(id, main_files, init_bytes, std::uint32_t(chunk),
                                                std::uint32_t(authored_scene_index),cancel);
            } catch (const std::exception &e) {
                cancellation(cancel);
                increment("unresolved_activation_chunks");
                counts["last_activation_error"] = e.what();
            }
            for (auto &shape : rows) {
                // An unresolved source identity must survive de-duplication: two
                // identical poses can belong to mutually exclusive load roots.
                shape.activation["chunk"] = stream;
                shape.activation["row"] = shape.row;
                if (auto control = activation.find(shape.name); control != activation.end()) {
                    shape.resource_group = control->second.value("resource_group", std::uint64_t{});
                    shape.activation = control->second.at("activation");
                    if (shape.activation.contains("predicates"))
                        for (auto &predicate : shape.activation["predicates"]) {
                            if (predicate.value("kind", "") != "map_var")
                                continue;
                            auto config = map_configs.find(predicate.value("map_id_key", -1));
                            if (config == map_configs.end()) {
                                shape.activation["kind"] = "unknown";
                                shape.activation["reason"] = "unresolved authored map identifier";
                                continue;
                            }
                            predicate["map_id"] = config->second.at("mapIdStr");
                            auto variable_names = config->second.value("mapVarNumId2Name", Json::object());
                            const auto key = std::to_string(predicate.value("key", -1));
                            if (variable_names.is_object() && variable_names.contains(key) &&
                                variable_names.at(key).is_string())
                                predicate["key_name"] = variable_names.at(key);
                            else {
                                auto by_name = config->second.value("mapVarName2NumId", Json::object());
                                if (by_name.is_object())
                                    for (const auto &[name, value] : by_name.items())
                                        if (value.is_number_integer() && value == predicate.at("key")) {
                                            predicate["key_name"] = name;
                                            break;
                                        }
                            }
                        }
                    shape.provenance["activation"] = control->second.at("provenance");
                    increment("mapped_activation_shapes");
                }
                shapes.push_back({std::move(shape), stream, it->first});
            }
            increment("chunks");
        } catch (const std::exception &e) {
            cancellation(cancel);
            increment("failed_chunks");
            counts["last_chunk_error"] = e.what();
        }
    }
    std::set<std::uint64_t> wanted;
    for (const auto &instance : shapes)
        if (!instance.shape.collider.box)
            wanted.insert(instance.shape.collider.mesh);
    auto path_source = sources.find(hashes);
    require(path_source != sources.end(), "Dynamic collision path table missing");
    const auto paths = collision_paths(path_source->second.read(256u * 1024 * 1024), wanted);
    std::set<std::string> required;
    for (const auto &[key, path] : paths)
        if (auto it = collision_assets.find(path); it != collision_assets.end())
            required.insert(it->second);
    for (const auto &[group, index] : indexes) {
        cancellation(cancel);
        auto catalog = read_catalog(data, index, [&](const auto &name) { return required.contains(name); });
        if (catalog.files.empty())
            continue;
        require(catalog.version == version, "Dynamic collision bundle version changed");
        for (auto &[name, file] : catalog.files)
            sources.emplace(name, std::move(file));
    }
    std::map<std::uint64_t, std::vector<const Instance *>> instances;
    for (const auto &instance : shapes)
        instances[instance.shape.collider.box ? 0 : instance.shape.collider.mesh].push_back(&instance);
    std::vector<SupportPatch> result;
    std::set<std::uint64_t> ids;
    size_t bytes_used = 0;
    for (const auto &[mesh_key, rows] : instances) {
        cancellation(cancel);
        std::vector<Point> mesh;
        std::string mesh_path;
        try {
            if (!mesh_key)
                mesh = collision_box();
            else {
                mesh_path = paths.at(mesh_key);
                const auto split = mesh_path.rfind("##");
                require(split != mesh_path.npos, "Invalid dynamic collision mesh path");
                mesh = collision_mesh(unpack_vfs(sources.at(collision_assets.at(mesh_path)).read()),
                                      mesh_path.substr(split + 2));
            }
        } catch (const std::exception &e) {
            increment("omitted_mesh_instances", rows.size());
            counts["last_mesh_error"] = e.what();
            continue;
        }
        for (const auto *instance : rows) {
            cancellation(cancel);
            const auto &shape = instance->shape;
            SupportPatch patch;
            patch.id = support_id(id, instance->chunk, shape.row, shape.shape);
            require(ids.insert(patch.id).second, "Dynamic support identity collision");
            patch.name = shape.name;
            patch.chunk = instance->chunk;
            patch.row = shape.row;
            patch.shape = shape.shape;
            patch.resource_group = shape.resource_group;
            patch.activation = shape.activation;
            patch.provenance = shape.provenance;
            patch.provenance["init_file"] = instance->init;
            patch.provenance["mesh_path"] = mesh_path;
            patch.provenance["mesh_key"] = mesh_key;
            patch.provenance["generator_revision"] = support_generator_revision;
            require(mesh.size() <= support_byte_budget / sizeof(Point), "Dynamic support shape exceeds budget");
            patch.collision.reserve(mesh.size());
            for (auto p : mesh)
                patch.collision.push_back(collision_transform(shape.collider, p));
            if(scope_grids && !patch.collision.empty()) {
                Point low=patch.collision.front(),high=low;
                for(auto p:patch.collision) {
                    low.x=std::min(low.x,p.x);low.z=std::min(low.z,p.z);
                    high.x=std::max(high.x,p.x);high.z=std::max(high.z,p.z);
                }
                if(!intersects_level_grids(low,high,*scope_grids)) {increment("spatially_unrelated_shapes");continue;}
                patch.provenance["spatial_scope"]="complete-physical-body-intersects-authored-LevelConfig-grids";
            }
            if (shape.walkable)
                patch.faces = support_faces(patch.collision, cancel);
            bytes_used += patch.faces.size() * sizeof(NavigationFace) + patch.collision.size() * sizeof(Point);
            // A separate temporary allowance lets coverage pruning reduce the
            // final worker payload without unbounded extraction allocations.
            require(bytes_used <= 2 * support_byte_budget, "Dynamic support extraction budget exceeded");
            result.push_back(std::move(patch));
        }
    }
    try {
        append_prefab_supports(*this, id, main_files, path_source->second.read(256u * 1024 * 1024), map_configs,
                               scope_grids, result, counts, cancel, support_physics);
    } catch (const std::exception &e) {
        cancellation(cancel);
        increment("prefab_metadata_failures");
        counts["last_prefab_error"] = e.what();
    }
    remove_covered_support_faces(result, base, counts, cancel);
    deduplicate_support_patches(result, counts, cancel);
    bytes_used = 0;
    size_t face_count = 0, collision_count = 0;
    for (const auto &patch : result) {
        face_count += patch.faces.size();
        collision_count += patch.collision.size() / 3;
        bytes_used += patch.faces.size() * sizeof(NavigationFace) + patch.collision.size() * sizeof(Point) +
                      patch.activation.dump().size() + patch.provenance.dump().size() + patch.name.size() +
                      patch.chunk.size() + 256;
    }
    require(bytes_used <= support_byte_budget, "Dynamic support worker payload exceeds budget");
    std::sort(result.begin(), result.end(), [](const auto &a, const auto &b) { return a.id < b.id; });
    counts["patches"] = result.size();
    counts["faces"] = face_count;
    counts["collision_triangles"] = collision_count;
    counts["estimated_payload_bytes"] = bytes_used;
    counts["complete"] = counts.value("failed_chunks", 0) == 0 && counts.value("missing_chunks", 0) == 0 &&
                          counts.value("omitted_mesh_instances", 0) == 0 && counts.value("unsupported_bodies", 0) == 0 &&
                          counts.value("omitted_round_shapes", 0) == 0 && counts.value("omitted_convex_shapes", 0) == 0 &&
                          counts.value("prefab_failed_instances", 0) == 0 && counts.value("prefab_incomplete_instances", 0) == 0 &&
                          counts.value("prefab_unresolved_conditions", 0) == 0 && counts.value("prefab_budget_omissions", 0) == 0 &&
                          counts.value("prefab_metadata_failures", 0) == 0 &&
                          counts.value("prefab_metadata", Json::object()).value("invalid_models", 0) == 0;
    return result;
}
Json Installation::collision_cache(const std::string &id, const std::filesystem::path &output,
                                   const Cancel &cancel) {
    const auto info = levels.find(id);
    require(info != levels.end() && info->second.valid && !info->second.grids.empty(),
            "Missing collision scene grids");
    const auto world = info->second.seamless ? id.substr(0, id.find('_')) : id;
    const auto prefix = "Data/Streaming/PC/" + world + "/Streaming/";
    const std::string hashes = "Data/ExtendData/Main/StringPathHash.bin";
    std::map<std::string, FileEntry> sources;
    std::set<std::string> required{hashes};
    for (auto [x, z] : info->second.grids)
        for (const auto *kind : {"Init", "Streaming"})
            required.insert(prefix + kind + "ChunkData_" + std::to_string(x) + "_" + std::to_string(z) +
                            "_0_0.bytes");
    for (auto &[group, path] : indexes) {
        cancellation(cancel);
        auto cat = read_catalog(data, path, [&](const auto &name) { return required.contains(name); });
        if (cat.files.empty())
            continue;
        require(cat.version == version, "Collision catalog version changed");
        for (auto &[name, entry] : cat.files)
            sources.emplace(name, std::move(entry));
    }
    Json counts = Json::object();
    std::vector<ColliderShape> shapes;
    for (auto [x, z] : info->second.grids) {
        cancellation(cancel);
        auto suffix = "ChunkData_" + std::to_string(x) + "_" + std::to_string(z) + "_0_0.bytes";
        auto a = sources.find(prefix + "Init" + suffix), b = sources.find(prefix + "Streaming" + suffix);
        if (a == sources.end() || b == sources.end()) {
            counts["missing_chunks"] = counts.value("missing_chunks", 0) + 1;
            continue;
        }
        try {
            auto unpack = [](const FileEntry &entry) {
                auto raw = entry.read();
                Cursor r(raw);
                auto n = r.get<unsigned>();
                return lz4_decode(r.take(raw.size() - 4), n, true);
            };
            auto decoded = collision_shapes(unpack(a->second), unpack(b->second), counts);
            shapes.insert(shapes.end(), decoded.begin(), decoded.end());
            counts["chunks"] = counts.value("chunks", 0) + 1;
        } catch (const std::exception &e) {
            counts["failed_chunks"] = counts.value("failed_chunks", 0) + 1;
            counts["last_chunk_error"] = e.what();
        }
    }
    std::set<std::uint64_t> wanted;
    for (auto &s : shapes)
        if (!s.box)
            wanted.insert(s.mesh);
    // This installation's global string/path index is 170 MiB. Keep its separate
    // bounded allowance; ordinary bundles retain the default 128 MiB limit.
    const auto paths = collision_paths(sources.at(hashes).read(256u * 1024 * 1024), wanted);
    required.clear();
    for (auto &[key, path] : paths)
        if (auto it = collision_assets.find(path); it != collision_assets.end())
            required.insert(it->second);
    for (auto &[group, index] : indexes) {
        cancellation(cancel);
        auto cat = read_catalog(data, index, [&](const auto &name) { return required.contains(name); });
        if (cat.files.empty())
            continue;
        require(cat.version == version, "Collision bundle version changed");
        for (auto &[name, file] : cat.files)
            sources.emplace(name, std::move(file));
    }
    // Decode each mesh once, then release it after all matching instances.
    std::map<std::uint64_t, std::vector<const ColliderShape *>> instances;
    std::set<std::array<std::uint32_t, 14>> poses;
    for (auto &s : shapes) {
        std::array<std::uint32_t, 14> pose{};
        const auto mesh = s.box ? 0 : s.mesh;
        pose[0] = std::uint32_t(mesh);
        pose[1] = std::uint32_t(mesh >> 32);
        pose[2] = std::bit_cast<std::uint32_t>(s.position.x);
        pose[3] = std::bit_cast<std::uint32_t>(s.position.y);
        pose[4] = std::bit_cast<std::uint32_t>(s.position.z);
        for (size_t i = 0; i < 9; ++i)
            pose[5 + i] = std::bit_cast<std::uint32_t>(s.matrix[i / 3][i % 3]);
        if (poses.insert(pose).second)
            instances[mesh].push_back(&s);
        else
            counts["duplicate_shapes"] = counts.value("duplicate_shapes", 0) + 1;
    }
    std::vector<Point> triangles;
    for (auto &[key, rows] : instances) {
        cancellation(cancel);
        try {
            std::vector<Point> mesh;
            if (!key)
                mesh = collision_box();
            else {
                const auto &path = paths.at(key);
                auto split = path.rfind("##");
                require(split != path.npos, "Invalid collision mesh name");
                mesh = collision_mesh(unpack_vfs(sources.at(collision_assets.at(path)).read()),
                                      path.substr(split + 2));
            }
            if (mesh.size() > 96000000 - triangles.size() ||
                rows.size() > (96000000 - triangles.size()) / mesh.size())
                throw std::length_error("Collision triangle budget exceeded");
            for (auto s : rows)
                for (auto p : mesh)
                    triangles.push_back(collision_transform(*s, p));
            counts["retained_shapes"] = counts.value("retained_shapes", size_t{}) + rows.size();
        } catch (const std::length_error &) {
            throw;
        } catch (const std::exception &e) {
            counts["omitted_mesh_instances"] = counts.value("omitted_mesh_instances", size_t{}) + rows.size();
            counts["last_mesh_error"] = e.what();
        }
    }
    cancellation(cancel);
    std::vector<CollisionWall> walls;
    const auto wall_prefix = "Data/Json/LevelData/" + id + "/";
    for (auto it = connection_files.lower_bound(wall_prefix);
         it != connection_files.end() && it->first.starts_with(wall_prefix); ++it) {
        cancellation(cancel);
        try {
            auto bytes = it->second.read();
            if (bytes.empty() || bytes.front() != 43)
                continue;
            auto part = collision_walls(bytes);
            walls.insert(walls.end(), part.begin(), part.end());
        } catch (const std::exception &e) {
            counts["unsupported_wall_files"] = counts.value("unsupported_wall_files", 0) + 1;
            counts["last_wall_error"] = e.what();
        }
    }
    counts["air_wall_segments"] = walls.size();
    write_collision_cache(output, id, version, triangles, walls);
    return {{"scene", id},
            {"version", version},
            {"generator_revision", collision_generator_revision},
            {"triangles", triangles.size() / 3},
            {"complete", false},
            {"counts", counts},
            {"limitations",
             {"base partitions only", "round/convex and unknown options omitted",
              "scripted air walls remain conditional; live doors and hazards not inferred"}}};
}
Image Installation::plan(const Scene &scene, int tier, const Cancel &cancel) {
    require(scene.version == version, "Scene resource version changed");
    auto rects = plan_rectangles(scene.config, tier);
    require(!rects.empty(), "No native plan for requested floor");
    const auto &basic = scene.config.at("basic");
    auto lo = basic.at("worldRectLeftBottom"), hi = basic.at("worldRectRightTop");
    Image canvas;
    double sx = 0, sy = 0;
    std::map<std::string, std::string> mapping;
    for (auto &[path, bundle] : scene_artwork.at(scene.id))
        mapping[std::filesystem::path(path).stem().string()] = bundle;
    for (auto &[name, rect] : rects.items()) {
        cancellation(cancel);
        auto image = decode_texture(unpack_vfs(files.at(mapping.at(name)).read()), name);
        auto a = rect.at("worldLeftBottom"), b = rect.at("worldRightTop");
        const double tx = image.width / (b["x"].get<double>() - a["x"].get<double>()),
                     ty = image.height / (b["y"].get<double>() - a["y"].get<double>());
        require(std::isfinite(tx) && std::isfinite(ty) && tx > 0 && ty > 0, "Invalid plan tile bounds");
        auto w = std::llround((hi["x"].get<double>() - lo["x"].get<double>()) * tx),
             h = std::llround((hi["y"].get<double>() - lo["y"].get<double>()) * ty);
        require(w > 0 && h > 0 && w <= 16384 && h <= 16384, "Invalid plan atlas size");
        if (canvas.rgba.empty()) {
            canvas.width = unsigned(w);
            canvas.height = unsigned(h);
            canvas.rgba.resize(checked_size(std::uint64_t(w) * h * 4));
            sx = tx;
            sy = ty;
        }
        require(w == canvas.width && h == canvas.height, "Inconsistent plan pixel scales");
        auto x = std::llround((a["x"].get<double>() - lo["x"].get<double>()) * sx),
             y = std::llround((hi["y"].get<double>() - b["y"].get<double>()) * sy);
        for (unsigned row = 0; row < image.height; ++row) {
            auto dest_y = y + row;
            if (dest_y < 0 || dest_y >= canvas.height)
                continue;
            auto left = std::max(0ll, x),
                 right = std::min(static_cast<long long>(canvas.width), x + image.width);
            if (left >= right)
                continue;
            std::memcpy(canvas.rgba.data() + (dest_y * canvas.width + left) * 4,
                        image.rgba.data() + (size_t(row) * image.width + left - x) * 4,
                        size_t(right - left) * 4);
        }
    }
    return canvas;
}
Json scene_metadata(const Scene &s) {
    return {{"scene_id", s.id},
            {"display_name", s.name},
            {"resource_version", s.version},
            {"config", s.config},
            {"tier_names", s.tier_names},
            {"floor_regions", s.floor_regions},
            {"has_plan", s.has_plan},
            {"geometry_kind", s.geometry_kind},
            {"navigation_ready", s.navigation_ready},
            {"navigation_protocols_ready", s.navigation_protocols_ready},
            {"navigation_requests", s.navigation_requests},
            {"navigation_selection", s.navigation_selection},
            {"load_timings_ms", s.load_timings_ms},
            {"mechanisms", s.mechanisms},
            {"interactive_inventory", s.interactives},
            {"interactive_inventory_count", s.interactives.size()},
            {"mechanism_graph", s.mechanism_graph},
            {"connections", s.connections},
            {"supports", s.supports},
            {"support_diagnostics", s.support_diagnostics},
            {"effects", s.effects},
            {"effect_diagnostics", s.effect_diagnostics},
            {"warnings", s.warnings},
            {"chunks", s.geometry.chunks},
            {"tiles", s.geometry.tiles},
            {"faces", s.geometry.faces.size()},
            {"triangles", s.geometry.triangles.size() / 3}};
}
} // namespace endfield_map::assets
