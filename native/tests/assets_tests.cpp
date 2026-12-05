#include "assets/archive.hpp"
#include "assets/connections.hpp"
#include "assets/collision.hpp"
#include "assets/bridges.hpp"
#include "assets/supports.hpp"
#include "assets/interactive_capabilities.hpp"
#include <cmath>
#include <iostream>
using namespace endfield_map::assets;
void check(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}
template <class F> void rejects(F action) {
    bool rejected = false;
    try {
        action();
    } catch (const std::exception &) {
        rejected = true;
    }
    check(rejected, "Malformed input was accepted");
}
// A complete root template, deliberately placing the enabling/model components
// after the curve component. This catches prefix-only readers and scope mixing.
Bytes capability_fixture() {
    Bytes bytes;
    auto add=[&]<class T>(T value) {
        auto p=reinterpret_cast<const std::uint8_t *>(&value);bytes.insert(bytes.end(),p,p+sizeof(T));
    };
    auto byte=[&](unsigned value){add(std::uint8_t(value));};
    byte(26);add(100u);add(4);add(100u);add(0);add(3);
    byte(54);byte(1);add(1);
    byte(2);add(200u);byte(2);add(3u);add(1);
    byte(2);add(std::uint64_t(2));add(UINT32_MAX-1);
    byte(111);byte(1);add(0);
    byte(250);add(std::uint16_t(332));byte(4);add(1.f);byte(0);add(550u);add(1.f);
    add(0.f);add(0.f);byte(0);add(1.f);byte(0);
    add(0);add(0);add(0);add(0);
    byte(3);add(1); // ActionSerializedMap, one actual nested ActionBase union.
    byte(84);byte(8);byte(0);add(123);byte(0);add(UINT32_MAX);add(0);byte(0);byte(0);add(-1);
    add(0);add(0);
    add(.5f);byte(0);add(0);
    byte(255);byte(0);add(0); // Null dictionary versus present, zero-prefix empty dictionary.
    add(-1);add(0);byte(1);add(0);add(-1);byte(0);byte(0);
    return bytes;
}
Bytes instance_fixture() {
    Bytes bytes;
    auto add=[&]<class T>(T value){auto p=reinterpret_cast<const std::uint8_t *>(&value);bytes.insert(bytes.end(),p,p+sizeof(T));};
    auto byte=[&](unsigned value){add(std::uint8_t(value));};
    byte(25);add(0);add(std::uint64_t(0));add(0);add(std::uint64_t(0));add(100u);add(32);byte(0);byte(0);
    add(std::uint64_t(77));byte(0);
    for(float n:{1.f,2.f,3.f,0.f,0.f,0.f,1.f,1.f,1.f})add(n);
    byte(0);add(0);add(-1);add(-1);byte(0);byte(0);byte(0);add(-1);add(-1);add(0.f);
    // CombinedConditionRuntime -> nested mission condition, then ordinary properties.
    byte(0);byte(3);add(0);byte(0);add(1);byte(4);byte(3);add(0);add(1);add(1);add(100u);
    add(1);byte(2);add(200u);byte(2);add(3u);add(1);byte(2);add(std::uint64_t(7));add(UINT32_MAX-1);
    return bytes;
}
Bytes script_fixture(bool manual_action=false,bool padded_dictionary=false) {
    Bytes bytes;
    auto add=[&]<class T>(T value){auto p=reinterpret_cast<const std::uint8_t *>(&value);bytes.insert(bytes.end(),p,p+sizeof(T));};
    auto byte=[&](unsigned value){add(std::uint8_t(value));};
    byte(28);
    if(manual_action) {
        byte(2);byte(3);add(1);byte(250);add(std::uint16_t(991));byte(9);
        byte(0);add(41);byte(0);add(UINT32_MAX);add(0);byte(0);byte(0);add(-1);
        byte(7);add(41);add(2);byte('u');byte('i');byte(0);add(-1);byte(0);
        byte(4);add(550u);add(-1);add(0);add(UINT32_MAX);
        add(2);byte('{');byte('}');add(0);add(0);byte(255);
    } else byte(255);
    add(0);byte(0);byte(0);byte(0);add(1);add(0);add(0.f);byte(0);add(0);add(0);
    add(1);add(40001u);auto slot=instance_fixture();
    const std::uint64_t owner=123;std::memcpy(slot.data()+5,&owner,sizeof(owner));
    bytes.insert(bytes.end(),slot.begin(),slot.end());
    add(0);add(UINT32_MAX-1);add(0);
    if(padded_dictionary) {
        add(1);add(std::uint64_t(500));byte(13);byte(17);byte(0);add(std::uint64_t(500));
        add(2);
        add(std::uint64_t(101));add(2);add(0xdeadbeefu);
        add(std::uint64_t(102));add(3);add(0xcafebabeu);
        add(0);byte(0);add(0.f);
        for(unsigned i=0;i<11;++i)add(0);
    } else add(0);
    add(0);add(std::uint64_t(0));add(0);add(0);add(0);
    add(0);add(0);add(owner);add(0);add(1);add(0);
    add(1);add(9u);byte(1);byte(9); // exact Leader trigger union, base fields then derived.
    byte(0);add(0);byte(1);add(0);add(9u);add(0);byte(0);byte(0);byte(1);
    return bytes;
}
// Minimal, real FlatBuffer wrapper for one ECS body. Both chunk halves use the
// same row identity so tests exercise production dispatch and property decoding.
Bytes support_chunk_fixture(const Bytes &body, bool single) {
    Bytes bytes(4);
    auto allocate = [&](size_t n) { const auto p = bytes.size(); bytes.resize(p + n); return p; };
    auto put = [&]<class T>(size_t p, T value) { std::memcpy(bytes.data() + p, &value, sizeof(value)); };
    auto reference = [&](size_t p, size_t q) { put(p, unsigned(q - p)); };
    auto table = [&](unsigned n, unsigned present) {
        const auto v = allocate(4 + n * 2), p = allocate(4 + n * 4);
        put(v, std::uint16_t(4 + n * 2)); put(v + 2, std::uint16_t(4 + n * 4));
        put(p, std::int32_t(p - v));
        for (unsigned i = 0; i < n; ++i)
            put(v + 4 + i * 2, std::uint16_t((present & (1u << i)) ? 4 + i * 4 : 0));
        return p;
    };
    const auto top = table(6, 1u << 5); put(0, unsigned(top));
    const auto rows = allocate(8); put(rows, 1u); reference(top + 24, rows);
    const auto row = table(4, 0xbu); reference(rows + 4, row); put(row + 8, std::uint8_t(5));
    const auto name = allocate(12); put(name, 7u); std::memcpy(bytes.data() + name + 4, "fixture", 7);
    reference(row + 4, name);
    const auto properties = table(6, (1u << 3) | (1u << 5)); reference(row + 16, properties);
    const auto keys = allocate(12); put(keys, 2u);
    put(keys + 4, single ? 0x05000000u : 0x09000000u);
    put(keys + 8, single ? 0x05010000u : 0x09010000u); reference(properties + 16, keys);
    const auto values = allocate(12); put(values, 2u); reference(properties + 24, values);
    const auto outer = table(1, 1u); reference(values + 4, outer);
    const auto inner = table(1, 1u); reference(outer + 4, inner);
    const auto blob = allocate(4 + body.size()); put(blob, unsigned(body.size()));
    std::memcpy(bytes.data() + blob + 4, body.data(), body.size()); reference(inner + 4, blob);
    const auto mesh = allocate(8); put(mesh, std::uint64_t(987)); reference(values + 8, mesh);
    return bytes;
}
int main() {
    try {
        namespace authoring=endfield_map::mechanisms::authoring;
        auto lookup=[](unsigned token) {
            if(token==100)return std::string("fixture_template");
            if(token==200)return std::string("curve_move_mode");
            if(token==550)return std::string("fixture_model");
            throw std::runtime_error("Unexpected fixture string token");
        };
        auto capability_bytes=capability_fixture();
        authoring::Properties overrides{
            {"curve_move_mode","fixture","instance-component",89,3,{{1,0}}},
            {"curve_move_mode","fixture","instance-component",99,3,{{3,0}}},
            {"curve_move_mode","fixture","instance-entity",UINT32_MAX,3,{{7,0}}}};
        auto capabilities=interactive_capabilities(capability_bytes,100,100,lookup,overrides,"fixture",
                                                   interactive_schema_resource_version());
        check(capabilities.complete && capabilities.components.size()==3 && capabilities.model==550 &&
                  capability_semantic(capabilities,"enabled_curve_motion"),
              "Full component reader stopped at an earlier component or lost the model");
        auto curve=component_with_semantic(capabilities,"curve_configuration");
        check(curve && curve->component_index==89 && curve->key=="Comp_InteractiveCustomCurveMove" &&
                  authoring::integer(curve->properties,"curve_move_mode")==1,
              "Component property ownership was merged with an unrelated scope");
        check(authoring::integer(capabilities.entity_properties,"curve_move_mode")==7,
              "Entity properties were discarded or merged into a component blackboard");
        InteractiveCapabilities launch;
        InteractiveComponent launcher;launcher.component="Beyond.Gameplay.Core.JumpMachineComponent";
        launcher.properties={{"free_jump","test","template",150,1,{{0,0}}},
                             {"target_position","test","template",150,11,{{0,0},{0,0},{0,0}}}};
        launch.entity_properties={{"target_position","test","instance-entity",UINT32_MAX,11,
                                   {{0x3f800000,0},{0x40000000,0},{0x40400000,0}}}};
        std::string launch_issue;
        auto destinations=launch_destinations(launch,launcher,launch_issue);
        check(destinations.size()==1 && destinations[0].x==1 && destinations[0].y==2 &&
                  destinations[0].z==3 && launch_issue.empty(),
              "Common launch behavior read its target from the wrong property scope");
        launcher.properties[0].values[0].bits=1;
        check(launch_destinations(launch,launcher,launch_issue).empty() && !launch_issue.empty(),
              "Free directional launch acquired a fixed destination");
        launcher.properties.erase(launcher.properties.begin());
        check(launch_destinations(launch,launcher,launch_issue).empty(),
              "Unknown launch mode acquired a fixed destination");
        InteractiveComponent lift_button;lift_button.component="Beyond.Gameplay.Core.InteractiveLifterButtonComponent";
        lift_button.properties={{"target","test","instance-component",59,13,{{123,0}}}};
        auto call=lift_call_binding(lift_button,launch_issue);
        check(call && call->target==123 && call->floor==0 && launch_issue.empty(),
              "Native lift button missing-floor default was lost");
        lift_button.properties.push_back({"target_state","test","instance-component",59,3,{{2,0}}});
        call=lift_call_binding(lift_button,launch_issue);
        check(call && call->floor==2,"Explicit lift call floor was overwritten by the default");
        lift_button.properties.back().type=1;
        check(!lift_call_binding(lift_button,launch_issue) && !launch_issue.empty(),
              "Invalid explicit lift call floor became the missing-floor default");
        lift_button.properties.pop_back();lift_button.component="Beyond.Gameplay.Core.CommonSwitchComponent";
        check(!lift_call_binding(lift_button,launch_issue),"Lift-specific default leaked to an unrelated switch");
        auto instance_bytes=instance_fixture();const auto instance_size=instance_bytes.size();instance_bytes.push_back(99);
        auto instance=read_interactive_instance_wire(instance_bytes,lookup);
        check(instance.at("_bytes")==instance_size && instance.at("levelLogicId")==77 &&
                  instance.at("progressLockCondition").at("union_tag")==0 && instance.at("properties").size()==1 &&
                  instance.at("properties")[0].at("key")=="curve_move_mode",
              "Full instance reader confused the condition union with ordinary properties or consumed the next object");
        auto script_bytes=script_fixture();auto script=read_interactive_script_wire(script_bytes,lookup);
        check(script.at("scriptId")==123 && script.at("interactives")[0][0]==40001 &&
                  script.at("interactives")[0][1].at("belongLevelScriptId")==123 &&
                  script.at("triggerVolumes")[0][1].at("union_tag")==1 &&
                  script.at("triggerVolumes")[0][1].at("fields").at("usePointCheck")==true,
              "Script slot identity or inherited trigger union fields were lost");
        script_bytes.push_back(99);
        rejects([&]{read_interactive_script_wire(script_bytes,lookup);});
        auto manual_bytes=script_fixture(true);
        auto manual_script=read_interactive_script_wire(manual_bytes,lookup);
        const auto &manual=manual_script.at("actionMap").at("dataMap").at("actionList")[0].at("fields").at("manualValue");
        check(manual.at("_uid")=="ui" && manual.at("_param1_serialized")=="{}" &&
                  manual.at("_eventName").at("constValue").at("text")=="fixture_model",
              "Custom formatter inline strings were confused with pooled strings or recursively read as the outer wrapper");
        // The first inline string must not consume an arbitrary tail.
        const auto inline_length_offset=36u;
        const std::int32_t invalid_length=16*1024*1024+1;
        std::memcpy(manual_bytes.data()+inline_length_offset,&invalid_length,sizeof(invalid_length));
        rejects([&]{read_interactive_script_wire(manual_bytes,lookup);});
        auto padded_script=read_interactive_script_wire(script_fixture(false,true),lookup);
        const auto &padded_map=padded_script.at("modules")[0][1].at("fields").at("anchorPointToIndexMap");
        check(padded_map==Json::array({Json::array({101,2}),Json::array({102,3})}),
              "Unmanaged dictionary pair padding shifted the next key or consumed the following field");
        auto wrong_version=interactive_capabilities(capability_bytes,100,100,lookup,{},"fixture",0);
        check(!wrong_version.complete && wrong_version.components.empty() && !wrong_version.unknowns.empty(),
              "Version-incompatible component schema produced a capability");
        capability_bytes.push_back(0);
        auto trailing=interactive_capabilities(capability_bytes,100,100,lookup,{},"fixture",
                                               interactive_schema_resource_version());
        check(!trailing.complete && trailing.components.empty() && !trailing.unknowns.empty(),
              "An unparsed template tail was silently accepted");
        check(supported_dynamic_support(0, 1) && !supported_dynamic_support(0, 3) &&
                  !supported_dynamic_support(0, 0) && !supported_dynamic_support(16, 1) &&
                  !supported_dynamic_support(32, 1),
              "Trigger, disabled, IgnoreCollider or Unwalkable became support");
        // Native 72-byte ECS single-mesh layout. The nonzero shape tag is
        // deliberately unlike the gameplay options: the old reader confused
        // +60 with +56 and rejected a real floor as an unknown option mask.
        Bytes single_body(72);
        auto single_value = [&]<class T>(size_t offset, T value) {
            std::memcpy(single_body.data() + offset, &value, sizeof(value));
        };
        single_value(0, 1.f); single_value(4, 2.f); single_value(8, 3.f);
        single_value(24, 1.f); single_value(28, 4u);
        single_value(32, 6u); single_value(36, 0x12345678u);
        single_value(40, 2.f); single_value(44, 3.f); single_value(48, 4.f);
        single_value(52, 60u); single_value(56, 0x454002u);
        single_value(60, 0xb37e45a8u); single_value(64, 25u);
        const auto single = decode_single_support_collider(single_body, 987);
        check(single.flags == 0x454002u && single.tag == 0xb37e45a8u && single.physics_layer == 6 &&
                  single.layer == 25 && single.collider.mesh == 987 &&
                  single.provenance.at("actor_tag") == 0x12345678u &&
                  single.provenance.at("surface_type") == 6 && single.provenance.at("cooking_options") == 30,
              "Single ECS options, shape tag, physical layer or packed surface fields were conflated");
        const auto single_point = collision_transform(single.collider, {1, 1, 1});
        check(single_point.x == 3 && single_point.y == 5 && single_point.z == 7,
              "Single ECS body transform lost its authored scale or position");
        const PrefabSupportPhysicsPolicy single_policy{1u << 6, (1u << 6) | (1u << 12), 101};
        check(supported_ecs_support_collider(single, single_policy) &&
                  walkable_ecs_support_collider(single, single_policy),
              "Verified passive single-mesh options rejected a physical floor");
        for (auto unsafe : {1u, 8u, 16u, 32u, 64u, 0x80000000u}) {
            auto changed = single; changed.flags |= unsafe;
            check(!supported_ecs_support_collider(changed, single_policy),
                  "Single ECS floor accepted an unsafe or unverified gameplay option");
        }
        for (auto packed : {0u, 24u, 27u, 0x400u | 25u}) {
            auto changed = single; changed.layer = packed;
            check(!supported_ecs_support_collider(changed, single_policy),
                  "Disabled, trigger or unsupported packed single shape became a floor");
        }
        auto other_layer = single; other_layer.physics_layer = 12;
        check(supported_ecs_support_collider(other_layer, single_policy) &&
                  !walkable_ecs_support_collider(other_layer, single_policy),
              "Non-walkable physical layer became support or lost its obstacle");
        for (auto layer : {3u, 25u, 32u, UINT32_MAX}) {
            other_layer.physics_layer = layer;
            check(!supported_ecs_support_collider(other_layer, single_policy),
                  "Packed surface bits substituted for the actual physical layer");
        }
        check(!supported_ecs_support_collider(single, {}) &&
                  !supported_ecs_support_collider(single, {~0u, ~0u, 0}) &&
                  !supported_ecs_support_collider(single, {1u << 6, 1u << 12, 101}),
              "Missing, unversioned or inconsistent movement profile silently allowed a single floor");
        other_layer.physics_layer = 29;
        check(walkable_ecs_support_collider(other_layer, {1u << 29, 1u << 29, 202}),
              "Single floor layers were hardcoded to the current map profile");
        other_layer.physics_layer = 31;
        check(walkable_ecs_support_collider(other_layer, {0x80000000u, 0x80000000u, 202}),
              "Single floor rejected the unsigned highest valid physical layer bit");
        auto trace_single = single; trace_single.flags |= 0x2000u;
        check(walkable_ecs_support_collider(trace_single, single_policy),
              "Verified UseTraceDither camera option was treated as a physical blocker");
        auto plain_single = single; plain_single.flags = 0;
        check(walkable_ecs_support_collider(plain_single, single_policy),
              "Unmodified single-mesh floor no longer supported");
        single_value(56, 0x20000u);
        auto single_chunk = support_chunk_fixture(single_body, true);
        Json ecs_counts = Json::object();
        auto single_shapes = support_shapes(single_chunk, single_chunk, ecs_counts, {}, single_policy);
        check(single_shapes.size() == 1 && single_shapes[0].walkable &&
                  single_shapes[0].activation.at("kind") == "unknown",
              "Single Stairs body lost support or invented runtime activation");
        Bytes compound_body(124);
        auto compound_value = [&]<class T>(size_t offset, T value) {
            std::memcpy(compound_body.data() + offset, &value, sizeof(value));
        };
        compound_value(24, 1.f); compound_value(28, 5u); compound_value(32, 6u);
        compound_value(36, 123u); compound_value(56, 1u); // common header, one triangle mesh
        compound_value(88, 1.f); compound_value(92, 0x20000u);
        compound_value(96, 988609813u); compound_value(100, 57u); compound_value(104, 30u);
        compound_value(108, 1.f); compound_value(112, 1.f); compound_value(116, 1.f);
        auto decode_compound = [&](const PrefabSupportPhysicsPolicy &policy) {
            const auto chunk = support_chunk_fixture(compound_body, false);
            Json counts = Json::object();
            return support_shapes(chunk, chunk, counts, {}, policy);
        };
        auto compound_shapes = decode_compound(single_policy);
        check(compound_shapes.size() == 1 && compound_shapes[0].walkable &&
                  compound_shapes[0].flags == 0x20000u && compound_shapes[0].tag == 988609813u &&
                  compound_shapes[0].physics_layer == 6 && compound_shapes[0].layer == 57 &&
                  compound_shapes[0].activation.at("kind") == "unknown",
              "Compound Stairs options, physical layer or tag were confused or activation was bypassed");
        for (auto unsafe : {1u, 8u, 16u, 32u, 64u, 0x80000000u}) {
            compound_value(92, 0x20000u | unsafe);
            check(decode_compound(single_policy).empty(), "Stairs masked an unsafe compound option");
        }
        compound_value(92, 0x20000u);
        check(decode_compound({}).empty(), "Compound Stairs invented a missing physics profile");
        compound_value(32, 12u);
        compound_shapes = decode_compound(single_policy);
        check(compound_shapes.size() == 1 && !compound_shapes[0].walkable,
              "Compound Stairs bypassed the actual walkable layer mask");
        compound_value(32, 32u);
        check(decode_compound(single_policy).empty(), "Compound actor accepted invalid physical layer 32");
        compound_value(32, 6u); compound_value(100, 59u);
        check(decode_compound(single_policy).empty(), "Compound Stairs trigger became physical support");
        // Ordinary static floor: an authored compound mesh can be absent from
        // NavMesh without losing its physical standing surface. Never broaden
        // that recovery to triggers, unwalkable layers or unknown modifiers.
        compound_value(100, 57u); compound_value(92, 0u);
        auto static_floor = decode_compound(single_policy).at(0);
        check(static_support_collider(static_floor, single_policy),
              "A verified static compound floor was excluded from standing recovery");
        static_floor.name = "unrelated-model";
        static_floor.collider.position = {100, -50, 800};
        check(static_support_collider(static_floor, single_policy),
              "Static floor policy depended on model name or location");
        for (auto flags : {8u, 16u, 32u, 0x81808u, 0x80000000u}) {
            auto invalid = static_floor; invalid.flags = flags;
            check(!static_support_collider(invalid, single_policy), "Unsafe static option became ground");
        }
        auto invalid_floor = static_floor; invalid_floor.layer |= 2u;
        check(!static_support_collider(invalid_floor, single_policy), "Static trigger became ground");
        invalid_floor = static_floor; invalid_floor.physics_layer = 12;
        check(!static_support_collider(invalid_floor, single_policy), "Non-walkable static mesh became ground");
        check(!static_support_collider(plain_single, single_policy),
              "Standing recovery accepted a body absent from the static solid cache");
        single_value(52, 61u);
        rejects([&] { decode_single_support_collider(single_body, 987); });
        single_value(52, 60u); single_value(28, 5u);
        rejects([&] { decode_single_support_collider(single_body, 987); });
        rejects([&] { decode_single_support_collider(Bytes(68), 987); });
        std::vector<Point> floor{{0, 2, 0}, {0, 2, 2}, {2, 2, 2}, {0, 2, 0}, {2, 2, 2}, {2, 2, 0}};
        auto support = support_faces(floor);
        auto planar=support;
        check(prune_small_planar_supports(planar,.385f)==0,
              "Standing-plane area rejected an ordinary subdivided floor");
        merge_coplanar_support_faces(planar);
        check(planar.size()==1 && planar[0].count==4,
              "Coplanar floor triangles did not merge into their exact convex boundary");
        auto tiny=support;
        for(auto &f:tiny)for(unsigned k=0;k<f.count;++k) {
            f.points[k].x*=.1f;f.points[k].z*=.1f;
        }
        check(prune_small_planar_supports(tiny,.385f)==2 && tiny.empty(),
              "Tiny planar decoration acquired a character-sized standing surface");
        auto folded=support;folded[1].points[2].y+=.05f;
        check(prune_small_planar_supports(folded,3.f)==2 && folded.empty(),
              "Non-coplanar facets were aggregated into one large standing plane");
        std::vector<Point> ring;
        for(int x=0;x<3;++x)for(int z=0;z<3;++z)if(x!=1 || z!=1)
            for(auto p:std::vector<Point>{{float(x),0,float(z)},{float(x),0,float(z+1)},
                {float(x+1),0,float(z+1)},{float(x),0,float(z)},{float(x+1),0,float(z+1)},
                {float(x+1),0,float(z)}})ring.push_back(p);
        auto hole=support_faces(ring);merge_coplanar_support_faces(hole);
        double ring_area=0;
        for(const auto &f:hole)for(unsigned k=1;k+1<f.count;++k) {
            auto a=f.points[0],b=f.points[k],c=f.points[k+1];
            ring_area+=std::abs(double(b.x-a.x)*(c.z-a.z)-double(b.z-a.z)*(c.x-a.x))*.5;
        }
        check(hole.size()>1 && std::abs(ring_area-8)<1e-6 &&
              !support_corridor_contains(hole,{.5f,0,1.5f},{2.5f,0,1.5f},.1f,.39f),
              "Convex floor simplification filled an actual hole or changed surface area");
        check(supported_platform_mesh_flags(1) && supported_platform_mesh_flags(0x40001) &&
                  supported_platform_mesh_flags(0x81) && supported_platform_mesh_flags(0x40081) &&
                  !supported_platform_mesh_flags(0x40000) && !supported_platform_mesh_flags(0),
              "Known moving-platform physics flags were rejected or unmarked support was accepted");
        for(auto unsafe:{8u,16u,64u,0x20000u,0x80000u,0x80000000u})
            check(!supported_platform_mesh_flags(1|unsafe) && !supported_platform_mesh_flags(0x81|unsafe),
                  "Step notifications allowed an unsafe or unknown moving-platform flag");
        check(support.size() == 2 && support[0].neighbours[2] == 1 && support[1].neighbours[0] == 0,
              "Shared dynamic triangle edge was not joined");
        SupportFootprintIndex footprint(floor);
        check(footprint.contains({1, 2, 1}, .35f) && !footprint.contains({.1f, 2, .1f}, .35f) &&
                  !footprint.contains({1, 3, 1}, .35f),
              "Body footprint ignored boundary room, surface height or internal shared edges");
        std::vector<Point> skinny{{0, 2, 0}, {0, 2, 4}, {.2f, 2, 4}, {0, 2, 0}, {.2f, 2, 4}, {.2f, 2, 0}};
        check(!SupportFootprintIndex(skinny).contains({.1f, 2, 2}, .35f),
              "A connected but narrow strip was accepted as a standing footprint");
        std::vector<Point> finely_divided;
        for (unsigned i = 0; i < 20; ++i) {
            const float a = i * .1f, b = (i + 1) * .1f;
            finely_divided.insert(finely_divided.end(), {{a, 2, 0}, {a, 2, 2}, {b, 2, 2},
                                                        {a, 2, 0}, {b, 2, 2}, {b, 2, 0}});
        }
        check(SupportFootprintIndex(finely_divided).contains({1, 2, 1}, .35f),
              "Thin triangulation of a wide connected floor lost its standing footprint");
        auto mixed = floor;
        mixed.insert(mixed.end(), floor.begin(), floor.end());
        mixed.insert(mixed.end(), {{0, 2, 0}, {2, 2, 2}, {0, 2, 2}, // downward
                                  {0, 0, 0}, {0, 4, 0}, {0, 4, 4}, // wall
                                  {0, 2, 0}, {0, 2, 0}, {0, 2, 0}}); // degenerate
        check(support_faces(mixed).size() == 2, "Duplicate, downward, wall or degenerate support retained");
        check(support_faces({{0, 0, 0}, {0, 0, 1}, {1, 1, 1}}).size() == 1 &&
                  support_faces({{0, 0, 0}, {0, 0, 1}, {1, 1.1f, 1}}).empty(),
              "Character slope limit changed");
        SupportPatch dynamic;
        dynamic.id = support_id("test_lv001", "fb_streaming_01_123.bytes", 8, 0x20000000);
        dynamic.chunk = "fb_streaming_01_123.bytes";
        dynamic.faces = support;
        dynamic.collision = mixed;
        dynamic.activation = {{"kind", "unknown"}};
        auto serialized = Json::from_cbor(Json::to_cbor(Json(dynamic)));
        auto restored = serialized.get<SupportPatch>();
        check(restored.faces.size() == 2 && restored.collision.size() == mixed.size() &&
                  restored.faces[0].neighbours[2] == 1 && restored.activation.at("kind") == "unknown",
              "Dynamic support lost geometry, topology or uncertainty during worker transit");
        auto merged_patch=dynamic;
        merge_coplanar_support_faces(merged_patch.faces);
        auto merged_roundtrip=Json::from_cbor(Json::to_cbor(Json(merged_patch))).get<SupportPatch>();
        check(merged_roundtrip.faces.size()==1 && merged_roundtrip.faces[0].count==4,
              "Merged static floor polygon was rejected during worker transit");
        auto nonplanar=merged_patch;nonplanar.faces[0].points[3].y+=.2f;
        rejects([&]{Json(nonplanar).get<SupportPatch>();});
        auto concave=merged_patch;
        concave.faces[0].points[2]=concave.faces[0].points[0];
        rejects([&]{Json(concave).get<SupportPatch>();});
        check(dynamic.id == support_id("test_lv001", dynamic.chunk, 8, 0x20000000) &&
                  dynamic.id != support_id("test_lv002", dynamic.chunk, 8, 0x20000000) &&
                  dynamic.id != support_id("test_lv001", dynamic.chunk, 9, 0x20000000),
              "Dynamic support identity is unstable or aliases another scene/row");
        serialized["collision"].get_binary().push_back(0);
        rejects([&] { serialized.get<SupportPatch>(); });
        std::vector<SupportPatch> patches{dynamic};
        Geometry old_mesh;
        old_mesh.faces.push_back({{{-1, 2, -1}, {-1, 2, 3}, {3, 2, 3}, {3, 2, -1}}});
        Json covered = Json::object();
        remove_covered_support_faces(patches, old_mesh, covered);
        check(patches[0].faces.empty() && patches[0].collision.size() == mixed.size() && covered.at("covered_faces") == 2,
              "Covered dynamic supports were duplicated or obstruction geometry was lost");
        patches = {dynamic};
        old_mesh.faces[0].points[0].y = 4;
        remove_covered_support_faces(patches, old_mesh, covered);
        check(!patches[0].faces.empty(), "Different elevation was treated as existing navigation coverage");
        Geometry tiled_floor;
        tiled_floor.faces={{{{-1,2,-1},{-1,2,3},{1,2,3},{1,2,-1}}},
                           {{{1,2,-1},{1,2,3},{3,2,3},{3,2,-1}}}};
        patches={dynamic};remove_covered_support_faces(patches,tiled_floor,covered);
        check(patches[0].faces.empty(), "Adjacent NavMesh polygons failed to cover a spanning physical triangle");
        for(auto &p:tiled_floor.faces[1].points)if(p.x==1)p.x=1.2f;
        patches={dynamic};remove_covered_support_faces(patches,tiled_floor,covered);
        check(!patches[0].faces.empty(), "Vertex-only coverage concealed a real hole between polygons");
        // Duplicate/overlapping nav polygons must not double-count coverage.
        tiled_floor.faces.push_back(tiled_floor.faces[0]);
        patches={dynamic};remove_covered_support_faces(patches,tiled_floor,covered);
        check(!patches[0].faces.empty(), "Overlapping polygons double-counted coverage of an uncovered gap");
        patches={dynamic};remove_covered_support_faces(patches,tiled_floor,covered,{},.08f,0,true);
        double gap_area=0;
        for(const auto &f:patches[0].faces) {
            auto a=f.points[0],b=f.points[1],c=f.points[2];
            gap_area+=std::abs(double(b.x-a.x)*(c.z-a.z)-double(b.z-a.z)*(c.x-a.x))*.5;
            for(unsigned k=0;k<f.count;++k)
                check(f.points[k].x>=1-1e-5 && f.points[k].x<=1.2f+1e-5,
                      "Partial static ground recovery overlapped an authored navigation area");
        }
        check(std::abs(gap_area-.4)<1e-5, "Static gap clipping changed the actual uncovered floor area");
        patches={dynamic};remove_covered_support_faces(patches,tiled_floor,covered,{},.08f,.11f);
        check(patches[0].faces.empty(), "Removal-only boundary margin failed to prune a redundant nav erosion rim");
        auto duplicate = dynamic;
        duplicate.id = support_id("test_lv001", dynamic.chunk, 9, 0x20000000);
        patches = {dynamic, duplicate};
        deduplicate_support_patches(patches, covered);
        check(patches.size() == 1 && patches[0].provenance.at("duplicate_sources").size() == 1,
              "Identical support instance was duplicated or lost its source");
        duplicate.activation["condition"] = {{"kind", "map_var"}, {"key", 574}, {"value", 1}};
        patches = {dynamic, duplicate};
        deduplicate_support_patches(patches, covered);
        check(patches.size() == 2, "Mutually exclusive support sources were merged");
        rejects([&] { support_faces(floor, [] { return true; }); });
        Json support_counts = Json::object();
        rejects([&] { support_shapes(Bytes(16), Bytes(16), support_counts); });
        // Retained installed LevelData wall record (resource 29286495), with
        // the enclosing list count narrowed to this one complete group.
        const std::string wall_hex="2b0100000008028819e7c47232b743264af0c4c0794b420000d0410094b03f0200000000ff000000000000000000010000000a028819e7c47232b743264af0c4c07947420000c8410050c23e000172f2b0437272bd43ffffffff02000000a1fbe3c41344f0c46f37eac43850f0c4000000400000a0400200000072f2b04372f2b643feffffff2d3451d309000000925f0100";
        Bytes wall_bytes;
        for(size_t i=0;i<wall_hex.size();i+=2)wall_bytes.push_back(std::uint8_t(std::stoul(wall_hex.substr(i,2),nullptr,16)));
        auto walls=collision_walls(wall_bytes);
        check(walls.size()==1 && walls[0].id==90002 && walls[0].flags==2 &&
              std::abs(walls[0].low-353.8941f)<.001f && std::abs(walls[0].x0+1823.8634f)<.001f,
              "Authored air wall lost its shape or scripted condition");
        wall_bytes.pop_back();rejects([&]{collision_walls(wall_bytes);});
        Json collision_counts = Json::object();
        rejects([&] { collision_shapes(Bytes(16), Bytes(16), collision_counts); });
        constexpr unsigned railing = 0x9180A;
        check(supported_static_collider(true, 1, railing) && supported_static_collider(true, 1, 0) &&
                  supported_static_collider(false, 1, 0),
              "Known static box or mesh rejected");
        check(!supported_static_collider(false, 1, railing) && !supported_static_collider(true, 3, railing) &&
                  !supported_static_collider(true, 0, 0) && !supported_static_collider(false, 3, 0),
              "Box modifiers leaked to mesh, trigger or disabled collider");
        for (auto bit : {1u, 16u, 32u, 64u, 1024u, 1u << 31})
            check(!supported_static_collider(true, 1, railing | bit), "Unknown or unsafe collider flag accepted");
        const std::string bridge_hex="1ab6aa030004000000b6aa030003000000d9691509cdf46366971a3f5d050000009700fa4c01040000803f00c6aa0300";
        Bytes bridge_bytes;
        for(size_t i=0;i<bridge_hex.size();i+=2)bridge_bytes.push_back(std::uint8_t(std::stoul(bridge_hex.substr(i,2),nullptr,16)));
        check(interactive_model_reference(bridge_bytes,240310,240310)==240326,
              "Variable template prefix displaced authored Wuling bridge model");
        bridge_bytes.pop_back();rejects([&]{interactive_model_reference(bridge_bytes,240310,240310);});
        // Variable component diffs must be decoded before the optional model.
        const std::string variant_hex = "b9b003000e0000000000000000020000000000010200000011b40100010500000002ca5b0200020700000001000000020000000000000000db5a02000244b40200020600000000000000024cb40200020200000000000000024ca90300020500000001000000020000000000000000feffffff029b9d0400020100000001000000020100000000000000feffffff27b4010001020000000245910300020100000001000000020000000000000000feffffff02da630400020100000001000000020000000000000000feffffff0000000000000000000000000000000000000000000000000000003f0000000004000000000000000000000000000201bcb003000200000000000200ffffffff";
        auto with_variant = bridge_bytes;
        with_variant.push_back(0); // restore the deliberately truncated base prefix
        for(size_t i=0;i<variant_hex.size();i+=2)
            with_variant.push_back(std::uint8_t(std::stoul(variant_hex.substr(i,2),nullptr,16)));
        check(interactive_model_reference(with_variant,240310,241849)==241852,
              "Variable component overrides displaced modelId");
        with_variant.pop_back();
        rejects([&]{interactive_model_reference(with_variant,240310,241849);});
        Bytes spline{7,0};
        auto append_spline = [&]<typename T>(T value) {
            auto p = reinterpret_cast<const std::uint8_t *>(&value);
            spline.insert(spline.end(),p,p+sizeof(T));
        };
        append_spline(0u); append_spline(1u); append_spline(1.f); append_spline(2u);
        for (unsigned k=0;k<2;++k) {
            for(float v : {float(k),2.f*k,3.f*k,0.f,0.f,0.f,0.f,0.f,0.f,0.f,0.f,0.f,1.f,1.f})
                append_spline(v);
        }
        for(float v:{10.f,20.f,30.f,0.f,90.f,0.f}) append_spline(v);
        append_spline(42u);
        auto poses=platform_spline(spline,42);
        check(!poses.closed && poses.points.size()==2 && std::abs(poses.points[1].x-13)<.0001f &&
                  std::abs(poses.points[1].y-22)<.0001f && std::abs(poses.points[1].z-29)<.0001f,
              "Open rotated spline was offset by the entity root or used the wrong Euler order");
        rejects([&]{platform_spline(spline,43);});
        auto duplicate_spline=spline; duplicate_spline.insert(duplicate_spline.end(),spline.begin(),spline.end());
        rejects([&]{platform_spline(duplicate_spline,42);});
        auto curved_spline=spline;
        float tangent=1.f; std::memcpy(curved_spline.data()+18+12,&tangent,4);
        rejects([&]{platform_spline(curved_spline,42);});
        spline.pop_back(); rejects([&]{platform_spline(spline,42);});
        Connection moving{"platform",123,0,{{0,0,0},{0,10,0}}};
        moving.platform_decks={support,support}; moving.platform_legs={{{0,1}}};
        auto moving_json=Json(moving); auto restored_moving=moving_json.get<Connection>();
        check(restored_moving.platform_decks.size()==2 && restored_moving.platform_legs.size()==1 &&
                  restored_moving.platform_legs[0][0]==0 && restored_moving.platform_legs[0][1]==1,
              "One-way platform pose geometry changed during serialization");
        moving_json["platform_legs"]={{1,2}}; rejects([&]{moving_json.get<Connection>();});
        moving_json["platform_legs"]={{0,1}}; moving_json["platform_decks"].erase(1);
        rejects([&]{moving_json.get<Connection>();});
        // A manual state is an actual knot, not an assumed two-way journey.
        // Its full collider stays in first-pose world coordinates; every deck
        // keeps the physical top/root offset when translated to another state.
        auto manual_poses=manual_platform_poses(456,{{0,-10,0},{0,0,0},{5,10,0}},1,2,floor,floor);
        check(manual_poses.platform_motion=="callable_waypoints" && manual_poses.platform_state_indices==std::vector<int>{1,2} &&
                  manual_poses.platform_legs.empty() && manual_poses.platform_access.empty() && manual_poses.platform_collision.size()==floor.size() &&
                  manual_poses.platform_decks.size()==2 && manual_poses.platform_decks[1][0].points[0].x==5 &&
                  manual_poses.platform_decks[1][0].points[0].y==12,
              "Manual poses invented motion, lost state identity or changed physical top offset");
        auto unbound=Json(manual_poses).get<Connection>();
        check(unbound.platform_legs.empty() && unbound.platform_state_indices==manual_poses.platform_state_indices,
              "Unbound manual geometry became a usable transport on replay");
        rejects([&]{manual_platform_poses(456,{{0,0,0},{0,10,0}},0,2,floor,floor);});
        rejects([&]{manual_platform_poses(456,{{0,0,0},{0,0,0}},0,1,floor,floor);});
        rejects([&]{manual_platform_poses(456,{{0,0,0},{0,10,0}},0,1,{},floor);});
        rejects([&]{manual_platform_poses(456,{{0,0,0},{0,10,0}},0,1,floor,{});});
        // The same MultiCollider can contain a marked carrier and an ordinary
        // solid mesh. Keep the latter in full-body collision, without treating
        // its upward-facing triangles as extra boarding surfaces.
        auto platform_body=floor, unmarked_roof=floor;
        for(auto &p:unmarked_roof)p.y+=4;
        platform_body.insert(platform_body.end(),unmarked_roof.begin(),unmarked_roof.end());
        auto carrier_poses=manual_platform_poses(456,{{0,0,0},{0,10,0}},0,1,platform_body,floor);
        check(carrier_poses.platform_collision.size()==platform_body.size() &&
                  carrier_poses.platform_collision.back().y==6 &&
                  carrier_poses.platform_decks[0].size()==2 && carrier_poses.platform_decks[1].size()==2,
              "Unmarked solid platform mesh was lost from collision or became a carrier");
        for(size_t pose=0;pose<carrier_poses.platform_decks.size();++pose)
            for(const auto &face:carrier_poses.platform_decks[pose])for(unsigned i=0;i<face.count;++i)
                check(face.points[i].y==2+10*float(pose),"Unmarked roof acquired a boarding deck");
        ManualPlatformAccess operation;
        operation.id=789;operation.script_id=1001;operation.slot_id=3;operation.operation_id=9001;
        operation.from=0;operation.to=1;operation.position={1,2,1};
        operation.binding="script-owned-exclusive-platform+unique-dock-assignment";operation.source="fixture";
        operation.operation_component="Beyond.Gameplay.Core.InteractiveSimpleStateSwitchComponent";
        operation.operation_region={{"shape","sphere"},{"center",{1,2,1}},{"radius",1.2},
                                    {"space","world-player-body"},{"direction_checks",false}};
        manual_poses.platform_access.push_back(operation);manual_poses.platform_legs.push_back({0,1});
        auto bound_json=Json(manual_poses);auto bound=bound_json.get<Connection>();
        check(bound.platform_access.size()==1 && bound.platform_access[0].operation_id==9001 &&
                  bound.platform_access[0].regions.empty() && bound.platform_legs.size()==1 &&
                  bound.platform_access[0].operation_region.at("radius")==1.2,
              "Manual operation identity, direction or actual interaction sphere changed on replay");
        auto invalid=bound_json;invalid["platform_access"][0]["to"]=0;
        rejects([&]{invalid.get<Connection>();});
        invalid=bound_json;invalid["platform_legs"].push_back({1,0});
        rejects([&]{invalid.get<Connection>();});
        invalid=bound_json;invalid["platform_access"][0]["operation_region"]["radius"]=-1;
        rejects([&]{invalid.get<Connection>();});
        invalid=bound_json;invalid["platform_state_indices"]={1,1};
        rejects([&]{invalid.get<Connection>();});
        std::array<std::uint8_t, 32> key{};
        for (unsigned i = 0; i < 32; ++i)
            key[i] = static_cast<std::uint8_t>(i);
        std::array<std::uint8_t, 12> nonce{};
        nonce[3] = 9;
        nonce[7] = 0x4a;
        auto block = chacha20(Bytes(64), key, nonce, 1);
        const std::array<std::uint8_t, 16> reference{0x10, 0xf1, 0xe7, 0xe4, 0xd1, 0x3b, 0x59, 0x15,
                                                     0x50, 0x0f, 0xdd, 0x1f, 0xa3, 0x20, 0x71, 0xc4};
        check(std::equal(reference.begin(), reference.end(), block.begin()),
              "RFC8439 ChaCha20 vector mismatch");
        const std::string input = "123456789";
        check(crc32(View(reinterpret_cast<const std::uint8_t *>(input.data()), input.size())) == 0xcbf43926,
              "CRC vector mismatch");
        const Bytes expected{'a', 'b', 'c', 'd', 'a', 'b', 'c', 'd'};
        check(lz4_decode(Bytes{0x40, 'a', 'b', 'c', 'd', 4, 0}, 8) == expected, "LZ4 match mismatch");
        check(lz4_decode(Bytes{0x10, 'a', 'b', 'c', 'd', 0, 4}, 8, true) == expected, "Inverse LZ4 mismatch");
        rejects([] { lz4_decode(Bytes{0, 0, 0}, 4); });
        rejects([] { lz4_decode(Bytes{0xf0, 255}, 8); });
        rejects([] { lz4_decode(Bytes{0x40, 'a', 'b', 'c', 'd'}, 3); });
        rejects([] { unpack_vfs(Bytes(8)); });
        rejects([] { parse_spark(Bytes(12)); });
        rejects([] {
            Cursor r(Bytes{});
            r.get<int>();
        });
        rejects([] { brotli_decode(Bytes{255, 255, 255}); });
        check(brotli_decode(Bytes{0x0b, 0x02, 0x80, 'h', 'e', 'l', 'l', 'o', 0x03}) ==
                  Bytes({'h', 'e', 'l', 'l', 'o'}),
              "Brotli vector mismatch");
        Connection lift{"lift", 42200021008ULL, 0, {{1, 2, 3}, {1, 32, 3}}, {{123, {4, 2, 3}, 0, true}}};
        auto packet = Json::from_cbor(Json::to_cbor(Json(lift)));
        auto decoded = packet.get<Connection>();
        check(decoded.source == lift.source && decoded.points.at(1).y == 32 &&
                  decoded.buttons.at(0).inferred && decoded.buttons.at(0).position.x == 4,
              "Device path metadata changed in transit");
        packet["buttons"][0]["stop"] = 2;
        rejects([&] { packet.get<Connection>(); });
        packet["points"] = Json::array();
        packet["buttons"] = Json::array();
        rejects([&] { packet.get<Connection>(); });
        Connection gate{"door", 990, 0, {{1, 2, 3}, {1, 2, 3}}};
        Json envelope = {{"shape", 1},
                         {"center", {{"x", 1}, {"y", 2}, {"z", 3}}},
                         {"size", {{"x", 4}, {"y", 6}, {"z", 2}}}};
        auto volume = door_envelope(envelope, {10, 20, 30}, {0, 90, 0}, {.7f, .7f, .7f});
        check(std::abs(volume.center.x - 12.1f) < .001f && std::abs(volume.center.y - 21.4f) < .001f &&
                  std::abs(volume.center.z - 29.3f) < .001f && std::abs(volume.axes[0].z + 1.4f) < .001f &&
                  std::abs(volume.axes[1].y - 2.1f) < .001f,
              "Door model scale or rotation ignored");
        Json nav_obstacle={{"obstacleShape",0},{"localCenter",{1,2,3}},{"localRotation",{0,90,0}},
                           {"size",{4,6,2}}};
        auto nav_box=navigation_obstacle_box(nav_obstacle,{10,20,30},{0,90,0},{.7f,.7f,.7f});
        check(std::abs(nav_box.center.x-12.1f)<.001f && std::abs(nav_box.axes[0].x+1.4f)<.001f &&
                  std::abs(nav_box.axes[2].z+.7f)<.001f,"Navigation obstacle local rotation was discarded");
        nav_obstacle["localRotation"]={0,45,0};
        rejects([&]{navigation_obstacle_box(nav_obstacle,{},{},{1,1,2});});
        rejects([&] { door_envelope(envelope, {}, {}, {0, 1, 1}); });
        envelope["shape"] = 0;
        rejects([&] { door_envelope(envelope, {}, {}, {1, 1, 1}); });
        gate.blockers.push_back({{1, 4, 3}, {Point{2, 0, 0}, Point{0, 3, 0}, Point{0, 0, .2f}}});
        auto door_packet = Json::from_cbor(Json::to_cbor(Json(gate)));
        auto restored_gate = door_packet.get<Connection>();
        check(restored_gate.blockers.size() == 1 && restored_gate.blockers[0].axes[1].y == 3,
              "Door geometry lost in worker packet");
        door_packet["blockers"][0]["axes"][0] = {0, 0, 0};
        rejects([&] { door_packet.get<Connection>(); });
        door_packet = Json(gate);
        door_packet["blockers"][0]["axes"][0] = {2, 1, 0};
        rejects([&] { door_packet.get<Connection>(); });
        Connection bridge{"bridge", 101, 0, {{0, 0, 0}, {30, 8, 0}}};
        NavigationFace deck;
        deck.count = 3;
        deck.points = {Point{0, 0, 0}, Point{30, 8, 0}, Point{30, 8, 3}};
        bridge.deck.push_back(deck);
        bridge.deck_collision={Point{0,0,0},Point{30,8,0},Point{30,8,3}};
        packet = Json::from_cbor(Json::to_cbor(Json(bridge)));
        auto restored_bridge = packet.get<Connection>();
        check(restored_bridge.deck.size() == 1 && restored_bridge.deck[0].points[1].y == 8 &&
                  restored_bridge.deck[0].neighbours[0] == -1 && restored_bridge.deck_collision.size()==3 &&
                  restored_bridge.deck_collision[1].y==8,
              "Conditional bridge deck lost its shape or topology in transit");
        packet["deck"][0]["neighbours"][0] = 999;
        rejects([&] { packet.get<Connection>(); });
        packet["deck"] = Json::array();
        rejects([&] { packet.get<Connection>(); });
        packet=Json(bridge);packet["deck_collision"].push_back({0,0,0});
        rejects([&] { packet.get<Connection>(); });
        packet=Json(bridge);packet["deck_collision"][0][1]=nullptr;
        rejects([&] { packet.get<Connection>(); });
        check(classify_template("int_lifter_button").at(0) == "switch",
              "A lift button was classified as a second lift");
        check(classify_template("int_switch_doorunion_v2").at(0) == "switch",
              "A door control panel was classified as a blocking door");
        std::cout << "Native archive and device metadata tests passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
