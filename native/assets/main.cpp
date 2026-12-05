#include "archive.hpp"
#include "unity.hpp"
#include "scene.hpp"
#include "effects.hpp"
#include "interactive_capabilities.hpp"
#include <chrono>
#include <iostream>
#include <fstream>

using namespace endfield_map::assets;
namespace {
void save_json(const std::filesystem::path &path, const Json &value) {
    auto text = value.dump(2);
    write_file(path, View(reinterpret_cast<const std::uint8_t *>(text.data()), text.size()));
}
} // namespace
int wmain(int argc, wchar_t **argv) {
    try {
        if(argc==4 && std::wstring_view(argv[1])==L"--script-wire-audit") {
            const auto data=std::filesystem::path(argv[2])/L"Endfield_Data";
            auto indexes=catalog_paths(data);
            auto catalog=read_catalog(data,indexes.at("775A31D1"),[](const std::string &name) {
                return name.starts_with("Data/Json/LevelScriptData/") || name.starts_with("Data/Json/StringPool/");
            });
            require(catalog.version==interactive_schema_resource_version(),"script-schema-resource-version-mismatch");
            std::map<unsigned,Bytes> pages;
            auto lookup=[&](unsigned index) {
                const unsigned page=index/4000,slot=index%4000;
                auto [it,fresh]=pages.try_emplace(page);
                if(fresh) {
                    auto bytes=catalog.files.at("Data/Json/StringPool/StringPool"+std::to_string(page)+".byte").read();
                    Cursor h(bytes);if(!page)h.skip(4);
                    require(h.text(4)=="USPC" && h.get<unsigned>()==1 && h.get<unsigned>()==1,"Unsupported string-pool page");
                    const auto count=h.get<unsigned>();
                    const auto size=checked_size(h.get<unsigned>(),4*1024*1024);
                    const auto packed=h.get<unsigned>();
                    it->second=lz4_decode(h.take(packed),size);
                    require(count<=4000 && Cursor(it->second).get<unsigned>()==count,"Invalid string-pool size");
                }
                Cursor c(it->second);const auto count=c.get<unsigned>();require(slot<count,"String slot out of range");
                c.skip(slot*4);const auto offset=c.get<unsigned>();c.seek(4+count*4+offset);
                return c.text(checked_size(c.get<unsigned>(),4096));
            };
            Json report={{"schema",1},{"resource_version",catalog.version},{"component_schema",interactive_schema_identity()},
                         {"total",0},{"passed",0},{"failed",0},{"errors",Json::object()},{"scripts",Json::array()}};
            auto start=std::chrono::steady_clock::now();unsigned total=0,passed=0;
            for(const auto &[path,entry]:catalog.files)if(path.starts_with("Data/Json/LevelScriptData/")) {
                Json row={{"source",path},{"complete",false}};
                try {
                    const auto bytes=entry.read();row["bytes"]=bytes.size();
                    const auto script=read_interactive_script_wire(bytes,lookup);
                    row["script_id"]=script.at("scriptId");row["interactives"]=script.at("interactives").size();
                    row["trigger_volumes"]=script.at("triggerVolumes").size();row["complete"]=true;++passed;
                }catch(const std::exception &e) {
                    const std::string error=e.what();row["error"]=error;
                    auto category=error.substr(0,error.rfind(" at byte "));
                    auto &group=report["errors"][category];if(group.is_null())group={{"count",0},{"examples",Json::array()}};
                    group["count"]=group["count"].get<unsigned>()+1;
                    if(group["examples"].size()<8)group["examples"].push_back({{"source",path},{"error",error}});
                }
                report["scripts"].push_back(std::move(row));
                if(++total%250==0)std::cerr<<"scripts "<<total<<", passed "<<passed<<'\n';
            }
            report["total"]=total;report["passed"]=passed;report["failed"]=total-passed;
            report["elapsed_seconds"]=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
            save_json(argv[3],report);std::cout<<"scripts "<<total<<", passed "<<passed<<", failed "<<total-passed<<'\n';
            return passed==total?0:2;
        }
        if (argc == 5 && std::wstring_view(argv[1]) == L"--effects") {
            Installation installed(argv[2]);
            save_json(argv[4], effect_geometry_summary(installed.load(utf8(argv[3]))));
            return 0;
        }
        if (argc == 5 && std::wstring_view(argv[1]) == L"--dynamic-objects") {
            Installation installed(argv[2]);
            Json objects = Json::array();
            for (const auto &[name, bytes] : installed.dynamic_asset(utf8(argv[3]))) {
                if (name.ends_with(".resS") || name.ends_with(".resource"))
                    continue;
                SerializedFile file(bytes);
                for (const auto &o : file.objects) {
                    int type = file.class_id(o);
                    if (type == 43) {
                        // Render vertex arrays can exceed the diagnostic JSON
                        // budget. Cooked collision is decoded from raw bytes.
                        Cursor raw(slice(bytes, o.offset, o.size));
                        objects.push_back({{"file", name}, {"id", o.id}, {"type", type},
                                           {"data", {{"m_Name", raw.string32()}, {"raw_bytes", o.size}}}});
                    }
                    if (type == 1 || type == 4 || type == 65 || type == 64 || type == 114 || type == 95 || type == 135 || type == 135183052)
                        objects.push_back(
                            {{"file", name}, {"id", o.id}, {"type", type}, {"data", file.read(o)}});
                    else if (type != 43)
                        objects.push_back({{"file", name}, {"id", o.id}, {"type", type},
                                           {"data", {{"raw_bytes", o.size}}}});
                }
            }
            save_json(argv[4], objects);
            return 0;
        }
        if (argc == 5 && std::wstring_view(argv[1]) == L"--collision-cache") {
            Installation installed(argv[2]);
            save_json(std::filesystem::path(argv[4]).wstring()+L".json",
                      installed.collision_cache(utf8(argv[3]),argv[4]));
            return 0;
        }
        if (argc == 5 && std::wstring_view(argv[1]) == L"--supports") {
            Installation installed(argv[2]);
            auto scene = installed.load(utf8(argv[3]));
            Json patches = Json::array();
            for (const auto &patch : scene.supports) {
                Json row = patch;
                // Human-readable diagnostic summaries never expand binary
                // triangles into hundreds of megabytes of decimal JSON.
                row.erase("faces");
                row.erase("collision");
                row.erase("encoding");
                row["faces"] = patch.faces.size();
                row["collision_triangles"] = patch.collision.size() / 3;
                if (!patch.collision.empty()) {
                    auto low = patch.collision.front(), high = low;
                    for (const auto &p : patch.collision) {
                        low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
                        high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
                    }
                    row["bounds"] = {{low.x, low.y, low.z}, {high.x, high.y, high.z}};
                }
                patches.push_back(std::move(row));
            }
            save_json(argv[4], {{"scene", scene.id}, {"version", scene.version},
                               {"counts", scene.support_diagnostics}, {"patches", std::move(patches)},
                               {"warnings", scene.warnings}});
            return 0;
        }
        if (argc == 4 && std::wstring_view(argv[1]) == L"--scenes") {
            Installation installed(argv[2]);
            save_json(argv[3], installed.scenes());
            return 0;
        }
        if (argc == 5 && std::wstring_view(argv[1]) == L"--scene") {
            Installation installed(argv[2]);
            auto scene = installed.load(utf8(argv[3]));
            auto mesh = make_mesh(scene.geometry);
            auto json = scene_metadata(scene);
            json["render_vertices"] = {{"triangles", mesh.triangles.size()},
                                       {"lines", mesh.lines.size()},
                                       {"sides", mesh.sides.size()}};
            json["triangle_crc32"] =
                crc32(View(reinterpret_cast<const std::uint8_t *>(scene.geometry.triangles.data()),
                           scene.geometry.triangles.size() * sizeof(Point)));
            json["bounds"] = {mesh.low.x, mesh.low.y, mesh.low.z, mesh.high.x, mesh.high.y, mesh.high.z};
            save_json(argv[4], json);
            return 0;
        }
        if (argc == 6 && std::wstring_view(argv[1]) == L"--plan") {
            Installation installed(argv[2]);
            auto scene = installed.load(utf8(argv[3]));
            auto texture = installed.plan(scene, std::stoi(argv[4]));
            write_file(argv[5], texture.rgba);
            save_json(std::filesystem::path(argv[5]).wstring() + L".json",
                      {{"width", texture.width}, {"height", texture.height}, {"crc32", crc32(texture.rgba)}});
            return 0;
        }
        if (argc == 5 && std::wstring_view(argv[1]) == L"--texture") {
            auto texture = decode_texture(unpack_vfs(read_file(argv[2])), utf8(argv[3]));
            write_file(argv[4], texture.rgba);
            save_json(std::filesystem::path(argv[4]).wstring() + L".json",
                      {{"width", texture.width}, {"height", texture.height}, {"crc32", crc32(texture.rgba)}});
            return 0;
        }
        if (argc == 5 && std::wstring_view(argv[1]) == L"--objects") {
            auto files = unpack_vfs(read_file(argv[2]));
            save_json(argv[4], bundle_objects(files, std::stoi(argv[3])));
            return 0;
        }
        if (argc == 4 && std::wstring_view(argv[1]) == L"--spark") {
            auto parsed = parse_spark(read_file(argv[2]));
            save_json(argv[3], {{"name", parsed.first}, {"data", parsed.second}});
            return 0;
        }
        if (argc == 4 && std::wstring_view(argv[1]) == L"--unpack") {
            auto files = unpack_vfs(read_file(argv[2]));
            std::filesystem::path out = argv[3];
            std::filesystem::create_directories(out);
            Json manifest = Json::array();
            size_t index = 0;
            for (auto &[name, bytes] : files) {
                auto filename = std::to_string(index++) + ".bin";
                write_file(out / filename, bytes);
                manifest.push_back(
                    {{"name", name}, {"file", filename}, {"size", bytes.size()}, {"crc32", crc32(bytes)}});
            }
            save_json(out / L"manifest.json", manifest);
            std::cout << manifest.size() << " files\n";
            return 0;
        }
        if (argc == 6 && std::wstring_view(argv[1]) == L"--asset") {
            auto data = std::filesystem::path(argv[2]) / L"Endfield_Data";
            auto indexes = catalog_paths(data);
            auto group = utf8(argv[3]), name = utf8(argv[4]);
            auto catalog = read_catalog(data, indexes.at(group), [&](const auto &n) { return n == name; });
            auto bytes = catalog.files.at(name).read();
            write_file(argv[5], bytes);
            std::cout << bytes.size() << " bytes\n";
            return 0;
        }
        if (argc == 5 && std::wstring_view(argv[1]) == L"--catalog") {
            auto data = std::filesystem::path(argv[2]) / L"Endfield_Data";
            auto group = utf8(argv[3]);
            auto indexes = catalog_paths(data);
            auto catalog = read_catalog(data, indexes.at(group), [](const auto &) { return true; });
            Json entries = Json::object();
            for (auto &[name, e] : catalog.files)
                entries[name] = {{"chunk", utf8(e.chunk)},
                                 {"offset", e.offset},
                                 {"size", e.length},
                                 {"encrypted", e.iv.has_value()}};
            save_json(argv[4], {{"version", catalog.version}, {"files", entries}});
            return 0;
        }
        std::cerr << "map_assets_tool --asset <game root> <group> <asset path> <output>\n"
                     "map_assets_tool --script-wire-audit <game root> <output.json>\n"
                     "map_assets_tool --catalog <game root> <group> <output.json>\n"
                     "map_assets_tool --dynamic-objects <game root> <prefab path> <output.json>\n"
                     "map_assets_tool --unpack <bundle> <output directory>\n"
                     "map_assets_tool --spark <table> <output.json>\n";
        return 2;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
