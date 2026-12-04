#include "archive.hpp"
#include "unity.hpp"
#include "scene.hpp"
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
        if (argc == 5 && std::wstring_view(argv[1]) == L"--collision-cache") {
            Installation installed(argv[2]);
            save_json(std::filesystem::path(argv[4]).wstring()+L".json",
                      installed.collision_cache(utf8(argv[3]),argv[4]));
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
                     "map_assets_tool --catalog <game root> <group> <output.json>\n"
                     "map_assets_tool --unpack <bundle> <output directory>\n"
                     "map_assets_tool --spark <table> <output.json>\n";
        return 2;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
