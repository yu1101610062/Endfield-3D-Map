#pragma once
#include "unity.hpp"
#include "navigation_chunks.hpp"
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
struct LiftButton {
    std::uint64_t id;
    Point position;
    size_t stop;
    bool inferred;
};
struct NavigationFace;
struct DoorVolume {
    Point center;
    std::array<Point, 3> axes; // orthogonal half-axis vectors in world space
};
struct ManualPlatformAccess {
    std::uint64_t id = 0, script_id = 0, operation_id = 0;
    std::uint32_t slot_id = 0;
    int from = -1, to = -1; // indices in Connection.points/platform_decks
    Point position{}; // approach candidate; not an implied interaction radius
    std::vector<DoorVolume> regions; // actual operation regions only, never dock volumes
    std::string binding, source, operation_component;
    bool conditional = true;
    Json operation_region = Json::object(); // exact authored shape, e.g. sphere
};
void to_json(Json &, const ManualPlatformAccess &);
void from_json(const Json &, ManualPlatformAccess &);
struct Connection {
    std::string kind; // jump, lift, rope, platform, bridge or control (not a walkable edge)
    std::uint64_t source = 0, target = 0;
    std::vector<Point> points;
    std::vector<LiftButton> buttons;
    // Authored, transformed dynamic bridge navigation. These are conditional
    // surfaces, never inserted into the permanent scene geometry.
    std::vector<NavigationFace> deck;
    Point snap_extent{.5f, 1.f, .5f};
    std::vector<DoorVolume> blockers; // potential closed-door geometry, not permanent collision
    std::string blocker_evidence;
    // True prefab navigation transformed to each authored moving-platform
    // root pose in points. These are conditional poses of ONE moving body.
    std::vector<std::vector<NavigationFace>> platform_decks;
    // Native movement policy, expressed as directed reusable stop indices.
    // Unknown motion is never replaced by all-pairs or guessed return trips.
    std::vector<std::array<int, 2>> platform_legs;
    // Complete blocking mesh in the FIRST root pose's WORLD coordinates.
    // Other straight/fixed-orientation poses translate this same body.
    std::vector<Point> platform_collision;
    // Full collision for this single verified conditional static shape.
    // Used with deck support; never merge alternative future shapes here.
    std::vector<Point> deck_collision;
    // Manual state-indexed poses are distinct from autonomous PingPong stops.
    // Configuration binding supplies directed legs and their departure access.
    std::string platform_motion;
    std::vector<int> platform_state_indices;
    std::vector<ManualPlatformAccess> platform_access;
};
void to_json(Json &, const Connection &);
void from_json(const Json &, Connection &);
struct Vertex {
    Point position;
    std::uint32_t color = 0;
};
static_assert(sizeof(Vertex) == 16);
struct Face {
    std::vector<Point> points;
    unsigned area = 0;
    // Global polygon index, -1 boundary, or -2-side for an external tile portal.
    std::array<std::int32_t, 6> neighbours{-1, -1, -1, -1, -1, -1};
};
struct NavigationFace {
    std::array<Point, 6> points{};
    std::array<std::int32_t, 6> neighbours{-1, -1, -1, -1, -1, -1};
    std::uint32_t count = 0, area = 0;
};
// Authored physical standing geometry. DynamicStreaming sources still require
// their owning group's live state; verified static base-partition sources use
// an explicit always-active definition. Never infer activation from geometry.
struct SupportPatch {
    std::uint64_t id = 0;
    std::string name, chunk;
    std::uint32_t row = 0, shape = 0;
    std::uint64_t resource_group = 0;
    std::vector<NavigationFace> faces;
    std::vector<Point> collision;
    Json activation = Json::object(), provenance = Json::object();
};
void to_json(Json &, const SupportPatch &);
void from_json(const Json &, SupportPatch &);
// Potential geometry after an authored operation. These records never activate
// surfaces by themselves: current completion and state-specific geometry remain
// separate facts, including for reversible drawing/clearing operations.
struct EffectGeometry {
    std::uint64_t id = 0, source_entity = 0, dynamic_entity = 0;
    std::string model_id, model_path, origin;
    Point position{}, rotation{}, scale{1, 1, 1};
    bool transform_verified = false, geometry_verified = false;
    bool effect_binding_verified = false, completion_verified = false, geometry_ready_verified = false;
    bool reversible = true;
    std::vector<NavigationFace> faces;
    std::vector<Point> collision;
    Json conditions = Json::object(), references = Json::object(), evidence = Json::object();
    std::vector<std::string> unknown;
};
void to_json(Json &, const EffectGeometry &);
void from_json(const Json &, EffectGeometry &);
struct Geometry;
std::vector<NavigationFace> navigation_faces(const Geometry &);
struct Geometry {
    std::vector<Face> faces;
    std::vector<Point> triangles;
    std::vector<unsigned> triangle_faces;
    size_t chunks = 0, tiles = 0;
};
// Decode raw local navigation vertices. Dynamic surfaces apply their own TRS;
// their bake m_Position/m_Rotation must not be applied a second time.
Geometry navigation_tiles(const Json &);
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
    // Complete installed interactive registry, independent of UI categories.
    // Capability discovery must include unnamed/model-only/collider entities.
    Json interactives = Json::array();
    Json floor_regions = Json::array();
    Json mechanism_graph = Json::object();
    std::vector<Connection> connections;
    std::vector<SupportPatch> supports;
    Json support_diagnostics = Json::object();
    std::vector<EffectGeometry> effects;
    Json effect_diagnostics = Json::object();
    Json load_timings_ms = Json::object();
    std::vector<navchunks::Request> navigation_requests;
    navchunks::Selection navigation_selection;
    bool navigation_protocols_ready = true;
    bool navigation_ready = false;
    std::vector<std::string> warnings;
    bool has_plan = false;
    Geometry geometry;
};
class Installation {
    std::filesystem::path data;
    std::map<std::string, std::filesystem::path> indexes;
    std::map<std::string, FileEntry> files;
    std::map<std::string, FileEntry> connection_files;
    std::map<std::string, std::string> dynamic_navigation_assets;
    std::map<std::string, std::vector<std::string>> dynamic_dependencies;
    std::map<std::pair<std::string,std::string>, std::string> dependency_locations;
    std::map<std::string, std::string> collision_assets;
    std::map<std::string, Level> levels;
    std::map<std::string, Chunks> nav;
    std::map<std::string, std::map<std::string, Chunks>> partitions;
    std::map<std::pair<std::string, std::string>, std::vector<std::pair<std::string, std::string>>> artwork;
    std::map<std::string, std::map<std::string, std::string>> scene_artwork;
    Json configs = Json::object(), names = Json::object(), tier_names = Json::object();
    std::set<std::string> shared_worlds;
    Json mechanism_scenes = Json::object();
    Json interactive_scenes = Json::object();
    Json dynamic_scene_scopes = Json::object();
    Json map_regions;
    Json interactive_models;
    std::vector<std::string> mechanism_warnings;
    void manifest(View);
    void labels();
    void effect_geometry(Scene &, const Cancel &);
    void static_supports(Scene &, const Cancel &);
    Geometry navigation(const Chunks &, std::vector<std::string> &, const Cancel &);

  public:
    std::uint32_t version = 0;
    explicit Installation(const std::filesystem::path &game, const Cancel & = {});
    Json table(const std::string &);
    Json config_json(const std::string &);
    Json scenes() const;
    Scene load(const std::string &, const Cancel & = {}, bool allow_empty_geometry = false,
               const navchunks::Selection & = {});
    // Publish permanent display geometry before expensive navigation extraction.
    Scene load_base(const std::string &, const Cancel & = {}, bool allow_empty_geometry = false,
                    const navchunks::Selection & = {});
    void complete_scene(Scene &, const Cancel & = {});
    BundleFiles dynamic_asset(const std::string &, const Cancel & = {});
    BundleFiles dynamic_dependency(const std::string &asset, const std::string &external,
                                   const Cancel & = {});
    Json collision_cache(const std::string &, const std::filesystem::path &output, const Cancel & = {});
    std::vector<SupportPatch> support_patches(const std::string &, const Geometry &, Json &counts,
                                            const Cancel & = {});
    Image plan(const Scene &, int tier = -1, const Cancel & = {});
    Image patch(const Scene &, int tier, std::array<int, 4> box, unsigned atlas = 1500, const Cancel & = {});
};
Json plan_rectangles(const Json &, int tier = -1);
Json classify_template(std::string);
Json build_mechanisms(const Json &levels, const Json &registry, const Json &marks, const Json &track,
                      std::vector<std::string> &warnings, bool include_all_interactives = false);
Json scene_metadata(const Scene &);
} // namespace endfield_map::assets
