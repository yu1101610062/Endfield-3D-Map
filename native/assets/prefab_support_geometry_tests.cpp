#include "prefab_support_geometry.hpp"
#include "collision.hpp"
#include "effects.hpp"
#include "supports.hpp"
#include <cmath>
#include <iostream>

using namespace endfield_map::assets;
namespace {
constexpr PrefabSupportPhysicsPolicy fixture_policy{1u, 1u, 29286495u};
void check(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
Json xyz(float x, float y, float z) { return {{"x", x}, {"y", y}, {"z", z}}; }
Json identity() { return {{"x", 0}, {"y", 0}, {"z", 0}, {"w", 1}}; }
Json ref(std::int64_t id, int file = 0) { return {{"m_FileID", file}, {"m_PathID", id}}; }
Json row(int type, std::int64_t id, Json data) {
    return {{"file", "fixture-CAB"}, {"id", id}, {"type", type}, {"data", std::move(data)}};
}
Json object(std::int64_t id, bool active = true) {
    return row(1, id, {{"m_IsActive", active}, {"m_Name", "arbitrary-name"}, {"m_Layer", 0}});
}
Json transform_record(std::int64_t id, std::int64_t go, std::int64_t parent, Json position = xyz(0, 0, 0),
               Json scale = xyz(1, 1, 1), Json rotation = identity()) {
    return row(4, id, {{"m_GameObject", ref(go)}, {"m_Father", ref(parent)},
                      {"m_LocalPosition", std::move(position)}, {"m_LocalScale", std::move(scale)},
                      {"m_LocalRotation", std::move(rotation)}});
}
Json box_collider(std::int64_t id = 30, std::int64_t go = 20) {
    return row(65, id, {{"m_GameObject", ref(go)}, {"m_Enabled", true}, {"m_IsTrigger", false},
                       {"m_ColliderOptions", 0}, {"m_Size", xyz(4, 2, 6)}, {"m_Center", xyz(1, 1, 0)}});
}
Json fixture() {
    // An intentionally nonidentity serialized root must be REPLACED, not
    // multiplied. The child's authored two-metre offset remains in the result.
    return Json::array({object(10), transform_record(11, 10, 0, xyz(1000, 2000, 3000), xyz(5, 5, 5)),
                        object(20), transform_record(21, 20, 11, xyz(2, 0, 0)), box_collider()});
}
Json multi(std::int64_t id = 30, std::int64_t go = 20) {
    return row(135183052, id,
        {{"m_GameObject", ref(go)}, {"m_Enabled", true}, {"m_IsTrigger", false}, {"m_ColliderOptions", 0},
         {"m_ComplexMesh", ref(0)}, {"m_MeshColliders", Json::array()}, {"m_BoxColliders", Json::array()},
         {"m_ConvexMeshColliders", Json::array()}, {"m_CapsuleColliders", Json::array()},
         {"m_SphereColliders", Json::array()}});
}
Json mesh_shape(std::int64_t id = 900, int file = 3) {
    return {{"isTrigger", false}, {"gameplayOption", 0}, {"mesh", ref(id, file)},
            {"position", xyz(0, 3, 0)}, {"rotation", identity()}, {"scale", xyz(1, 2, 1)}};
}
PrefabSupportGeometry decode(const Json &rows, const PrefabSupportMeshResolver &resolver = {},
                             const PrefabSupportPhysicsPolicy &policy = fixture_policy) {
    return decode_prefab_support_objects(rows, resolver, {}, {}, {1, 1, 1}, {}, policy);
}
bool near(float a, float b) { return std::abs(a - b) < 1e-4f; }
std::pair<Point, Point> bounds(const std::vector<Point> &points) {
    check(!points.empty(), "Missing collision in bounds check");
    Point lo = points.front(), hi = lo;
    for (auto p : points) {
        lo = {(std::min)(lo.x, p.x), (std::min)(lo.y, p.y), (std::min)(lo.z, p.z)};
        hi = {(std::max)(hi.x, p.x), (std::max)(hi.y, p.y), (std::max)(hi.z, p.z)};
    }
    return {lo, hi};
}
void check_no_support(const PrefabSupportGeometry &result, const char *message) {
    check(!result.complete && result.collision.empty() && result.standing_collision.empty() &&
              result.faces.empty(), message);
}
} // namespace

int main() {
    try {
        auto rows = fixture();
        auto result = decode_prefab_support_objects(rows, {}, {10, 20, 30}, {0, 90, 0}, {2, 3, 4}, {}, fixture_policy);
        check(result.complete && result.collision.size() == 36 && result.standing_collision.size() == 36 &&
                  result.faces.size() == 2,
              "Standard box did not produce its physical body and upward top only");
        auto [lo, hi] = bounds(result.collision);
        check(near(lo.x, -2) && near(hi.x, 22) && near(lo.y, 20) && near(hi.y, 26) &&
                  near(lo.z, 20) && near(hi.z, 28), "Root replacement / child / world TRS order is wrong");
        for (const auto &face : result.faces)
            for (unsigned k = 0; k < face.count; ++k)
                check(near(face.points[k].y, 26), "Box underside was invented as standing support");
        auto flipped = effect_transform_collision(result.standing_collision, Json::array(), {}, {180, 0, 0}, {1, 2, 1});
        auto flipped_faces = support_faces(flipped);
        check(flipped_faces.size() == 2, "Standing geometry discarded sides needed by a later instance rotation");
        for (const auto &face : flipped_faces)
            for (unsigned k = 0; k < face.count; ++k)
                check(near(face.points[k].y, -40), "Instance rotation did not select the newly upward old bottom");

        // A physical blocker must remain collision without becoming a floor;
        // a walkable-only bit cannot create support without character collision.
        rows = fixture();
        rows[2]["data"]["m_Layer"] = 12;
        result = decode(rows, {}, {1u, 1u | (1u << 12), 123u});
        check(result.complete && result.collision.size() == 36 && result.standing_collision.empty() &&
                  result.faces.empty(), "Non-walkable collision layer became support or lost its obstacle");
        result = decode(rows, {}, {1u << 12, 1u, 123u});
        check(result.complete && result.collision.empty() && result.standing_collision.empty() &&
                  result.faces.empty(), "Walkable-only layer invented a physical floor");

        // Layer semantics come exclusively from the supplied profile, including
        // unusual layer numbers. Version binding is the caller's responsibility;
        // preserve its explicit identity instead of hardcoding this game's map.
        constexpr auto layer3 = std::uint32_t{1} << 3, layer29 = std::uint32_t{1} << 29;
        PrefabSupportPhysicsPolicy profile_a{layer3, layer3 | layer29, 101};
        PrefabSupportPhysicsPolicy profile_b{layer29, layer3 | layer29, 909};
        for (int layer : {3, 29}) {
            rows[2]["data"]["m_Layer"] = layer;
            auto a = decode(rows, {}, profile_a), b = decode(rows, {}, profile_b);
            check(a.complete && b.complete && a.collision.size() == 36 && b.collision.size() == 36,
                  "Arbitrary explicit collidable masks were replaced by a built-in mask");
            check((a.faces.size() == 2) == (layer == 3) && (b.faces.size() == 2) == (layer == 29),
                  "Arbitrary explicit walkable masks were ignored");
            check(a.diagnostics.at("physics_profile").at("resource_version") == 101 &&
                      b.diagnostics.at("physics_profile").at("resource_version") == 909,
                  "Explicit physics profile version identity was discarded");
        }
        rows[2]["data"]["m_Layer"] = 31;
        check(decode(rows, {}, {0x80000000u, 0x80000000u, 1}).faces.size() == 2,
              "Highest valid layer bit was treated as signed or invalid");
        check_no_support(decode(rows, {}, {}), "Missing physics profile silently enabled layers");
        check_no_support(decode(rows, {}, {0xffffffffu, 0xffffffffu, 0}),
                         "Missing profile version silently enabled layers");
        check(!decode_prefab_support_geometry({}, "fixture.prefab", {}, {}, {}, {1, 1, 1}).complete,
              "Public bundle API accepted a missing physics profile");
        rows = fixture();
        for (const auto &invalid : Json::array({-1, 32, 1.5, "6", nullptr})) {
            rows[2]["data"]["m_Layer"] = invalid;
            check_no_support(decode(rows), "Missing or invalid collider layer was guessed");
        }
        rows[2]["data"].erase("m_Layer");
        check_no_support(decode(rows), "Absent collider layer was replaced with default layer zero");
        rows = fixture();
        rows[2]["data"]["m_Layer"] = 3;
        rows[4]["type"] = 135;
        result = decode(rows);
        check(result.complete && result.collision.empty() && result.standing_collision.empty(),
              "Explicitly noncollidable unsupported shape was treated as a missing character obstacle");

        rows = fixture();
        rows[4] = multi();
        rows[4]["data"]["m_MeshColliders"] = Json::array({mesh_shape(), mesh_shape()});
        int calls = 0;
        auto resolver = [&](const std::string &file, int external, std::int64_t id) {
            check(file == "fixture-CAB" && external == 3 && id == 900, "Mesh PPtr identity was changed");
            ++calls;
            return collision_box();
        };
        result = decode(rows, resolver);
        check(result.complete && result.collision.size() == 72 && result.faces.size() == 2 && calls == 1,
              "HG triangle meshes were not decoded or exact repeated references were not cached");
        auto mesh_bounds = bounds(result.collision);
        check(near(mesh_bounds.first.x, 1) && near(mesh_bounds.second.x, 3) &&
                  near(mesh_bounds.first.y, 1) && near(mesh_bounds.second.y, 5),
              "HG shape pose was not applied before the child transform");

        // Verified passive options do not remove physical standing support.
        // Validate individual bits and compositions at both authored levels,
        // rather than blessing only the observed 0x6002 combination.
        for (unsigned options : {0u, 2u, 0x2000u, 0x4000u, 0x2002u, 0x4002u, 0x6000u, 0x6002u,
                                 0x10000u, 0x20000u, 0x40000u, 0x400000u, 0x454002u, 0x476002u}) {
            rows[4]["data"]["m_ColliderOptions"] = options;
            for (auto &shape : rows[4]["data"]["m_MeshColliders"]) shape["gameplayOption"] = options;
            const auto passive = decode(rows, resolver);
            check(passive.complete && passive.faces.size() == 2,
                  "Verified static options produced different floor eligibility in prefab format");
        }
        for (unsigned unsafe : {1u, 8u, 16u, 32u, 64u, 0x80000000u}) {
            rows[4]["data"]["m_ColliderOptions"] = 0x476002u;
            rows[4]["data"]["m_MeshColliders"][0]["gameplayOption"] = 0x476002u | unsafe;
            check(!decode(rows, resolver).complete, "Passive prefab options masked unsafe physics semantics");
        }
        rows[4]["data"]["m_ColliderOptions"] = 0x6000u;
        rows[4]["data"]["m_MeshColliders"][0]["gameplayOption"] = 0x600au;
        check(!decode(rows, resolver).complete, "Unwalkable bit hidden by camera options was silently accepted");
        rows[4]["data"]["m_MeshColliders"][0]["gameplayOption"] = 0x6002u;
        rows[4]["data"]["m_ColliderOptions"] = 0x6010u;
        check(!decode(rows, resolver).complete, "IgnoreCollider bit hidden by camera options was silently accepted");

        rows = fixture();
        rows[4] = multi();
        rows[4]["data"]["m_BoxColliders"] = Json::array({
            {{"isTrigger", false}, {"gameplayOption", 0}, {"position", xyz(0, 4, 0)},
             {"rotation", identity()}, {"size", xyz(6, 2, 4)}}});
        result = decode(rows);
        check(result.complete && result.faces.size() == 2, "HG box shape was not decoded");
        auto box_bounds = bounds(result.collision);
        check(near(box_bounds.first.x, -1) && near(box_bounds.second.x, 5) &&
                  near(box_bounds.first.y, 3) && near(box_bounds.second.y, 5), "HG box size or center is wrong");

        rows = fixture();
        rows[4] = row(64, 30, {{"m_GameObject", ref(20)}, {"m_Enabled", true}, {"m_IsTrigger", false},
                              {"m_Convex", false}, {"m_Mesh", ref(900, 3)}});
        calls = 0;
        result = decode(rows, resolver);
        check(result.complete && result.faces.size() == 2 && calls == 1, "Standard triangle MeshCollider failed");
        rows[4]["data"]["m_Convex"] = true;
        check_no_support(decode(rows, resolver), "Convex mesh was silently treated as triangle support");

        for (int driver_type : {95, 111}) {
            rows = fixture();
            rows.push_back(row(driver_type, 40, {{"m_GameObject", ref(10)}, {"m_Enabled", true}}));
            check_no_support(decode(rows), "Animated ancestor was mistaken for fixed support");
            rows.back()["data"]["m_Enabled"] = false;
            check(decode(rows).complete, "Disabled animation unnecessarily removed static support");
            // An enabled animator on an unrelated FX child is not an ancestor
            // of the collision hierarchy and must not reject the whole prefab.
            rows.back()["data"]["m_GameObject"] = ref(50);
            rows.back()["data"]["m_Enabled"] = true;
            rows.push_back(object(50));
            rows.push_back(transform_record(51, 50, 11));
            check(decode(rows).complete, "Unrelated animated FX subtree disabled the bridge");
        }
        rows = fixture();
        rows.push_back(row(54, 40, {{"m_GameObject", ref(10)}, {"m_IsKinematic", false}}));
        check_no_support(decode(rows), "Dynamic rigid body was mistaken for fixed support");
        rows.back()["data"]["m_IsKinematic"] = true;
        check(decode(rows).complete, "Kinematic body was rejected as a dynamic rigid body");

        rows = fixture();
        rows[0]["data"]["m_IsActive"] = false;
        result = decode(rows);
        check(result.complete && result.collision.empty(), "Inactive parent did not suppress child collision");
        rows = fixture();
        rows[4]["data"]["m_Enabled"] = false;
        check(decode(rows).complete && decode(rows).faces.empty(), "Disabled collider became support");
        rows[4]["data"]["m_Enabled"] = true;
        rows[4]["data"]["m_IsTrigger"] = true;
        check(decode(rows).complete && decode(rows).faces.empty(), "Trigger collider became support");

        rows = fixture();
        rows[4] = multi();
        auto ignored = mesh_shape();
        ignored["isTrigger"] = true;
        ignored["gameplayOption"] = 0xffffffffu;
        rows[4]["data"]["m_MeshColliders"] = Json::array({ignored});
        result = decode(rows);
        check(result.complete && result.collision.empty(), "Trigger mesh required an irrelevant dependency");
        ignored["isTrigger"] = false;
        rows[4]["data"]["m_MeshColliders"] = Json::array({ignored});
        check_no_support(decode(rows, resolver), "Unknown gameplay bits were masked out");

        rows = fixture();
        rows[4]["type"] = 135; // A sphere is not its axis-aligned bounding box.
        check_no_support(decode(rows), "Unsupported round collider invented a platform");
        rows = fixture();
        rows[4]["data"]["m_ColliderOptions"] = 4;
        check_no_support(decode(rows), "Unknown collider modifiers became standing support");
        rows = fixture();
        rows[3]["data"]["m_LocalScale"] = xyz(-1, 1, 1);
        check_no_support(decode(rows), "Unsupported reflected transform silently changed winding");
        rows = fixture();
        rows[3]["data"]["m_Father"] = ref(21);
        check_no_support(decode(rows), "Cyclic hierarchy was accepted");
        rows = fixture();
        rows[3]["data"]["m_Father"] = ref(11, 1);
        check_no_support(decode(rows), "External hierarchy was guessed from a local ID");

        rows = fixture();
        rows.push_back(object(50));
        rows.push_back(transform_record(51, 50, 0));
        rows.push_back(box_collider(60, 50));
        check(!decode(rows).complete, "Multiple prefab roots were merged at one root pose");
        rows = fixture();
        rows.push_back(rows[4]);
        check_no_support(decode(rows), "Duplicate object identities were accepted");
        bool cancelled = false;
        try { decode_prefab_support_objects(fixture(), {}, {}, {}, {1, 1, 1}, [] { return true; }, fixture_policy); }
        catch (const std::exception &) { cancelled = true; }
        check(cancelled, "Cancellation was converted into an ordinary incomplete asset");
        std::cout << "prefab support geometry tests passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
