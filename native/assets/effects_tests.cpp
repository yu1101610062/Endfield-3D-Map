#include "effects.hpp"
#include <iostream>
#include <cmath>
using namespace endfield_map::assets;
namespace {
void check(bool yes, const char *message) {
    if (!yes)
        throw std::runtime_error(message);
}
Bytes paths_empty() {
    Bytes b(12);
    b[0] = 8;
    return b;
}
// Small authored ECS fixture, with actual flatbuffer relative references.
struct Fixture {
    Bytes bytes = Bytes(4);
    template <class T> void put(size_t p, T value) {
        std::memcpy(bytes.data() + p, &value, sizeof(value));
    }
    size_t alloc(size_t n) {
        auto p = bytes.size();
        bytes.resize(p + n);
        return p;
    }
    size_t table(unsigned n) {
        auto v = alloc(4 + 2 * n), o = alloc(4 + 4 * n);
        put<std::uint16_t>(v, std::uint16_t(4 + 2 * n));
        put<std::uint16_t>(v + 2, std::uint16_t(4 + 4 * n));
        put<std::int32_t>(o, std::int32_t(o - v));
        return o;
    }
    size_t field(size_t table, unsigned i) {
        auto v = table - std::int32_t(read(table));
        put<std::uint16_t>(v + 4 + 2 * i, std::uint16_t(4 + 4 * i));
        return table + 4 + 4 * i;
    }
    unsigned read(size_t p) const {
        unsigned v;
        std::memcpy(&v, bytes.data() + p, 4);
        return v;
    }
    void ref(size_t p, size_t target) {
        put<unsigned>(p, unsigned(target - p));
    }
    size_t array(size_t table, unsigned i, unsigned count, size_t stride) {
        auto p = alloc(4 + count * stride);
        put<unsigned>(p, count);
        ref(field(table, i), p);
        return p + 4;
    }
    void index(size_t p, unsigned type, unsigned grid, unsigned index) {
        put<unsigned>(p + 4, type);
        put<unsigned>(p + 8, grid);
        put<unsigned>(p + 12, index);
    }
    void group(size_t p, unsigned type, unsigned grid, unsigned index, unsigned count) {
        this->index(p, type, grid, index);
        put<unsigned>(p + 16, count);
        put<unsigned>(p + 20, count);
    }
};
Bytes model_fixture() {
    Fixture f;
    auto top = f.table(5);
    f.put<unsigned>(0, unsigned(top));
    f.put<unsigned>(f.field(top, 0), 100);
    auto rows = f.array(top, 3, 1, 4);
    auto grid = f.table(63);
    f.ref(rows, grid);
    f.put<unsigned>(f.field(grid, 0), 25);
    f.array(top, 4, 0, 4);
    auto indexes = f.array(grid, 5, 2, 16);
    f.index(indexes, 15, 25, 0);
    f.index(indexes + 16, 30, 25, 0);
    auto ids = f.array(grid, 17, 1, 16);
    f.put<std::uint64_t>(ids, 71);
    auto roots = f.array(grid, 33, 1, 84);
    f.put<unsigned>(roots, 37);
    f.group(roots + 8, 1, 25, 0, 2);
    auto resources = f.array(grid, 32, 1, 132);
    f.group(resources, 10, 25, 0, 1);
    auto groups = f.array(grid, 12, 1, 88);
    f.group(groups, 5, 25, 0, 1);
    auto model = f.array(grid, 7, 1, 104);
    for (unsigned i = 0; i < 3; ++i) {
        f.put<float>(model + 16 + 4 * i, float(10 + i));
        f.put<float>(model + 28 + 4 * i, float(20 + i));
        f.put<float>(model + 40 + 4 * i, float(i + 1));
    }
    f.put<std::uint64_t>(model + 64, 0x123456789abcdef0ULL);
    return f.bytes;
}
} // namespace
int main() {
    try {
        auto decoded = dynamic_effect_models({{"fixture.bytes", model_fixture()}}, {71});
        const auto &model = decoded.at("71").at(0).at("models").at(0);
        check(model.at("position") == Json::array({10.f, 11.f, 12.f}) &&
                  model.at("rotation") == Json::array({20.f, 21.f, 22.f}) &&
                  model.at("scale") == Json::array({1.f, 2.f, 3.f}),
              "Dynamic model TRS offsets changed");
        check(model.at("path_hash") == 0x123456789abcdef0ULL, "Dynamic model path reference changed");
        // A gameplay entity with the same numeric ID as a dynamic reference must
        // never supply the pose of that dynamic entity.
        Scene scene;
        scene.id = "fixture_lv001";
        scene.mechanisms = Json::array({{{"entity_id", "71"}, {"position", Json::array({500, 20, 500})}}});
        scene.mechanism_graph = {
            {"nodes",
             Json::array({{{"id", 42},
                           {"conditions", Json::object()},
                           {"properties", Json::array({{{"key", "dynamic_entity_id"},
                                                        {"type", 26},
                                                        {"values", Json::array({{{"bits", 71}}})}}})}}})}};
        unsigned asset_reads = 0;
        auto resolve = [&](const std::string &) {
            ++asset_reads;
            return BundleFiles{};
        };
        auto paths = paths_empty();
        load_effect_geometry(scene, {}, paths, Json::object(), resolve);
        check(scene.effects.size() == 1, "Missing unresolved dynamic recipe");
        const auto &e = scene.effects.front();
        check(e.dynamic_entity == 71 && e.source_entity == 42, "Dynamic namespace identity lost");
        check(!e.transform_verified && !e.geometry_verified && !e.effect_binding_verified &&
                  !e.geometry_ready_verified,
              "Gameplay namespace supplied dynamic proof");
        check(asset_reads == 0 && !e.unknown.empty(), "Unknown geometry was resolved or discarded");
        // Binary worker round-trip must retain unknown and reversible distinctions.
        Json j = e;
        auto restored = Json::from_cbor(Json::to_cbor(j)).get<EffectGeometry>();
        check(!restored.completion_verified && !restored.geometry_ready_verified && restored.reversible,
              "Unproven future geometry promoted on round-trip");
        check(restored.references == e.references && restored.unknown == e.unknown,
              "Evidence lost in serialization");
        bool forged_rejected = false;
        j["geometry_ready_verified"] = true;
        try {
            (void)Json::from_cbor(Json::to_cbor(j)).get<EffectGeometry>();
        } catch (const std::exception &) {
            forged_rejected = true;
        }
        check(forged_rejected, "Incomplete future shape proof accepted");
        bool rejected = false;
        try {
            dynamic_effect_models({{"wrong.bytes", Bytes{0, 0, 0, 0}}}, {71});
        } catch (const std::exception &) {
            rejected = true;
        }
        check(rejected, "Malformed ECS schema accepted");
        // Known successful-action binding still cannot prove a missing surface.
        Json operation = {
            {"paintingScrollConfigDatas",
             {{"71",
               {{"paintingObjConfigs",
                 Json::array({{{"decoId", 99}, {"mapVal", "fixture_var"}, {"cantBeenClear", false}}})}}}}}};
        load_effect_geometry(scene, {}, paths, operation, resolve);
        auto it = std::find_if(scene.effects.begin(), scene.effects.end(),
                               [](const auto &r) { return r.dynamic_entity == 99; });
        check(it != scene.effects.end() && it->effect_binding_verified && it->reversible,
              "Authored action binding missing");
        check(!it->geometry_verified && !it->geometry_ready_verified && it->conditions.at("value") == 1,
              "Action binding manufactured walkability");
        // A default-hidden navigation child is usable only when this one
        // future shape enables it AND every parent; alternate shapes cannot
        // lend each other missing activation facts.
        Json hierarchy =
            Json::array({{{"object_path", "Bridge/Deck"},
                          {"transform_chain", Json::array({{{"name", "Deck"}, {"active", false}},
                                                           {{"name", "Bridge"}, {"active", true}},
                                                           {{"name", "Root"}, {"active", true}}})}}});
        auto projection = [](Json nodes) {
            return Json{{"verified", true},
                        {"shapes", Json::array({{{"state", "future"},
                                                 {"active_nodes", nodes},
                                                 {"movable_surfaces", Json::object()}}})}};
        };
        Json witness;
        check(effect_surface_ready(hierarchy, projection({{"Bridge/Deck", true}}), witness),
              "Explicit future child activation rejected");
        check(!effect_surface_ready(hierarchy, projection({{"Bridge", true}}), witness),
              "Parent activation invented hidden child activation");
        check(
            !effect_surface_ready(hierarchy, projection({{"Bridge/Deck", true}, {"Bridge", false}}), witness),
            "Disabled future parent ignored");
        Json alternate = projection({{"Bridge/Deck", false}, {"Bridge", true}});
        alternate["shapes"].push_back(projection({{"Bridge/Deck", true}, {"Bridge", false}})["shapes"][0]);
        check(!effect_surface_ready(hierarchy, alternate, witness),
              "Mutually exclusive future shapes were combined");
        auto movable_on = projection({{"Bridge/Deck", true}});
        movable_on["shapes"][0]["movable_surfaces"] = {{"Bridge/Deck", true}};
        check(effect_surface_ready(hierarchy, movable_on, witness),
              "MovableSurface did not enable its named GameObject");
        auto disabled_component = hierarchy;
        disabled_component[0]["enabled"] = false;
        check(!effect_surface_ready(disabled_component, movable_on, witness),
              "GameObject activation overrode disabled navigation component");
        auto movable_off = projection({{"Bridge/Deck", false}});
        movable_off["shapes"][0]["movable_surfaces"] = {{"Bridge/Deck", false}};
        check(!effect_surface_ready(hierarchy, movable_off, witness),
              "MovableSurface failed to hide its navigation GameObject");
        Json transform_chain = Json::array({{{"position", {{"x", 1}, {"y", 0}, {"z", 0}}},
                                             {"rotation", {{"x", 0}, {"y", 0}, {"z", 0}, {"w", 1}}},
                                             {"scale", {{"x", 1}, {"y", 1}, {"z", 1}}}}});
        auto transformed = effect_transform_collision({{1, 0, 0}, {0, 0, 0}, {0, 0, 1}}, transform_chain,
                                                      {10, 20, 30}, {0, 90, 0}, {2, 3, 4});
        check(std::abs(transformed[0].x - 10) < .001f && std::abs(transformed[0].z - 26) < .001f &&
                  std::abs(transformed[2].x - 14) < .001f && std::abs(transformed[2].z - 28) < .001f,
              "Collider child TRS or Unity Euler order changed");
        EffectCollider solid;
        solid.hierarchy = hierarchy[0];
        solid.hierarchy["transform_chain"][0]["active"] = true;
        solid.decoded = true;
        solid.collision = {{0, 0, 0}, {0, 0, 1}, {1, 0, 0}};
        auto physical = project_effect_colliders({solid}, movable_off);
        check(physical.size() == 1 && physical[0].collision.empty(),
              "MovableSurface disabling its GameObject retained that object's collision");
        EffectCollider paper = solid;
        paper.hierarchy["object_path"] = "Paper/Deck";
        for (auto &p : paper.collision)
            p.x += 100;
        auto phases = projection({{"Bridge", true}, {"Paper", false}});
        phases["shapes"].push_back(projection({{"Bridge", false}, {"Paper", true}})["shapes"][0]);
        auto projected = project_effect_colliders({solid, paper}, phases);
        check(projected.size() == 2 && projected[0].complete && projected[1].complete &&
                  projected[0].collision.size() == 3 && projected[1].collision.size() == 3 &&
                  projected[0].collision[0].x == 0 && projected[1].collision[0].x == 100,
              "Mutually exclusive collider branches were unioned");
        EffectCollider unresolved = solid;
        unresolved.decoded = false;
        unresolved.collision.clear();
        auto partial = project_effect_colliders({solid, unresolved}, projection({{"Bridge", true}}));
        check(partial.size() == 1 && !partial[0].complete && !partial[0].faces.empty(),
              "Partial future collider set reported complete");
        EffectCollider steep = solid;
        steep.collision = {{0, 0, 0}, {0, 0, 1}, {0, 1, 0}};
        auto wall = project_effect_colliders({steep}, projection({{"Bridge", true}}));
        check(wall.size() == 1 && wall[0].complete && wall[0].faces.empty(),
              "Vertical collision became walkable floor");
        EffectCollider underside = solid;
        std::swap(underside.collision[1], underside.collision[2]);
        auto underside_result = project_effect_colliders({underside}, projection({{"Bridge", true}}));
        check(underside_result.size() == 1 && underside_result[0].faces.empty(),
              "Downward-facing collision became floor");
        // Per-frame diagnostic publication must not duplicate scene provenance.
        scene.supports.resize(100);
        for (auto &patch : scene.supports)
            patch.provenance = {{"large_fixture", std::string(4096, 'x')}};
        load_effect_geometry(scene, {}, paths, Json::object(), resolve);
        check(scene.effect_diagnostics.dump().size() < 4096,
              "Effect diagnostics duplicated per-patch provenance");
        std::cout
            << "effect geometry: namespace, unknown proof, malformed schema, reversible action passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
