#pragma once
#include "unity.hpp"
#include <set>
#include <functional>
#include <limits>

namespace endfield_map::assets {
using Cancel = std::function<bool()>;
inline void cancellation(const Cancel &test) {
    if (test && test())
        throw std::runtime_error("cancelled");
}
struct Point {
    float x = 0, y = 0, z = 0;
};
struct Vertex {
    Point position;
    std::uint32_t color = 0;
};
static_assert(sizeof(Vertex) == 16);
struct Face {
    std::vector<Point> points;
    unsigned area = 0;
};
struct Geometry {
    std::vector<Face> faces;
    std::vector<Point> triangles;
    std::vector<unsigned> triangle_faces;
    size_t chunks = 0, tiles = 0;
};
struct RenderMesh {
    std::vector<Vertex> triangles, lines, sides;
    Point low, high;
};
RenderMesh make_mesh(const Geometry &, const Cancel & = {});
struct Image {
    unsigned width = 0, height = 0;
    Bytes rgba;
};
Image decode_texture(const BundleFiles &, const std::string &name);
using Coord = std::pair<int, int>;
using Chunks = std::map<Coord, std::string>;
struct Level {
    bool valid = false, seamless = false;
    std::set<Coord> grids;
};
struct Scene {
    std::string id, name, geometry_kind = "navigation";
    std::uint32_t version = 0;
    Json config = Json::object(), tier_names = Json::object(), mechanisms = Json::array();
    std::vector<std::string> warnings;
    bool has_plan = false;
    Geometry geometry;
};
class Installation {
    std::filesystem::path data;
    std::map<std::string, std::filesystem::path> indexes;
    std::map<std::string, FileEntry> files;
    std::map<std::string, Level> levels;
    std::map<std::string, Chunks> nav;
    std::map<std::string, std::map<std::uint64_t, Chunks>> partitions;
    std::map<std::pair<std::string, std::string>, std::vector<std::pair<std::string, std::string>>> artwork;
    std::map<std::string, std::map<std::string, std::string>> scene_artwork;
    Json configs = Json::object(), names = Json::object(), tier_names = Json::object();
    std::set<std::string> shared_worlds;
    Json mechanism_scenes = Json::object();
    std::vector<std::string> mechanism_warnings;
    void manifest(View);
    void labels();
    Geometry navigation(const Chunks &, std::vector<std::string> &, const Cancel &);

  public:
    std::uint32_t version = 0;
    explicit Installation(const std::filesystem::path &game, const Cancel & = {});
    Json table(const std::string &);
    Json config_json(const std::string &);
    Json scenes() const;
    Scene load(const std::string &, const Cancel & = {});
    Image plan(const Scene &, int tier = -1, const Cancel & = {});
    Image patch(const Scene &, int tier, std::array<int, 4> box, unsigned atlas = 1500, const Cancel & = {});
};
Json plan_rectangles(const Json &, int tier = -1);
Json classify_template(std::string);
Json build_mechanisms(const Json &levels, const Json &registry, const Json &marks, const Json &track,
                      std::vector<std::string> &warnings);
Json scene_metadata(const Scene &);
} // namespace endfield_map::assets
