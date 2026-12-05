#include "authoring.hpp"
#include "policy.hpp"
#include "support_policy.hpp"
#include "interaction_json.hpp"
#include <iostream>
using namespace endfield_map;
using namespace mechanisms::authoring;
namespace {
void check(bool value, const char *why) { if (!value) throw std::runtime_error(why); }
Property prop(std::string key, unsigned type, unsigned component, std::initializer_list<Id> bits,
              std::string layer = "instance-component") {
    Property p; p.key = key; p.type = type; p.component = component; p.layer = layer; p.source = "test-partition";
    for (auto v : bits) p.values.push_back({v});
    return p;
}
template<class T> void put(assets::Bytes &b, T value) {
    const auto *p = reinterpret_cast<const std::uint8_t *>(&value);
    b.insert(b.end(), p, p + sizeof(value));
}
}
int main() {
    try {
        Properties p{prop("target_list", 14, 50, {9, 10}), prop("target", 13, 84, {11}),
                     prop("state", 3, 50, {1})};
        check(targets(p) == std::vector<Id>({9, 10, 11}), "Component references overwrote one another");
        auto refs = relations(7, p);
        check(refs.size() == 3 && refs[0]["relation"] == "entity-reference" && refs[0]["component"] == 50,
              "Raw references were lost or prematurely made walkable");
        auto defaults = prop("target_list", 14, 50, {12}, "template");
        p.push_back(defaults);
        check(targets(p) == std::vector<Id>({9, 10, 11}), "Template leaked through an instance override");
        p.push_back(prop("target_list", 14, 50, {}, "runtime"));
        check(targets(p) == std::vector<Id>({11}), "Explicit empty runtime list resurrected old targets");
        p.push_back(prop("target", 13, 84, {13}));
        check(targets(p).empty(), "Conflicting component values silently chose a recipient");
        p = {prop("position_list", 12, 5, {0, 0, 0, 0, 0x41a00000, 0})};
        check(points(p, "position_list").size() == 2 && points(p, "position_list")[1].y == 20,
              "Authored stop height changed");
        check(movement_hint("device", p) == "lift", "Authored lift stops lost their diagnostic hint");
        check(movement_hint("portal", p) == "portal", "Movement hints replaced a known special family");
        p[0].values[4].bits = 0x7fc00000;
        check(points(p, "position_list").empty(), "Nonfinite path accepted");
        p = {prop("level_event_id_attack", 8, 1, {0}), prop("use_level_event_attack", 2, 1, {1})};
        p[0].values[0].string_index = 99;
        p[0].values[0].text = "BridgeEvent";
        refs = relations(7, p);
        check(refs.size() == 1 && refs[0]["enabled"] == true && !refs[0].contains("target"),
              "Event acquired an invented entity recipient");
        // Exercise the actual serialized parser, including full-width IDs and
        // optional unresolved string tokens. Never round IDs through double.
        assets::Bytes bytes;
        put<unsigned>(bytes, 2);
        for (unsigned i = 0; i < 2; ++i) {
            put<std::uint8_t>(bytes, 2); put<unsigned>(bytes, i + 1); put<std::uint8_t>(bytes, 2);
            put<unsigned>(bytes, i ? 8 : 13); put<unsigned>(bytes, 1); put<std::uint8_t>(bytes, 2);
            put<Id>(bytes, i ? 0 : 9007199254740993ull); put<unsigned>(bytes, i ? 0xfffffffeu : 0);
        }
        auto lookup = [](unsigned n) -> std::string {
            if (n == 1) return "target";
            if (n == 2) return "level_event_id_attack";
            throw std::runtime_error("unresolved");
        };
        assets::Cursor cursor(bytes);
        auto decoded = read_properties(cursor, lookup, "level", 42);
        check(targets(decoded) == std::vector<Id>{9007199254740993ull} && !decoded[1].values[0].text,
              "Entity ID rounded or unknown string fabricated");
        auto packet = Json::from_cbor(Json::to_cbor(Json(decoded)));
        check(packet[0]["values"][0]["bits"] == 9007199254740993ull &&
              packet[1]["values"][0]["string_index"] == 0xfffffffeu,
              "Typed values lost in worker transport");
        bytes.pop_back(); bool rejected = false;
        try { assets::Cursor bad(bytes); read_properties(bad, lookup, "level", 42); }
        catch (const std::exception &) { rejected = true; }
        check(rejected, "Truncated property silently accepted");
        // Real authored vector trails exceed the former 512-atom limit. A
        // null temporary key must also survive without a pool lookup.
        assets::Bytes trail;
        put<unsigned>(trail, 1);
        put<std::uint8_t>(trail, 2); put<unsigned>(trail, UINT32_MAX); put<std::uint8_t>(trail, 2);
        put<unsigned>(trail, 12); put<unsigned>(trail, 774);
        for (unsigned i=0;i<774;++i) {
            put<std::uint8_t>(trail,2);put<Id>(trail,0);put<unsigned>(trail,UINT32_MAX-1);
        }
        assets::Cursor trail_cursor(trail);
        auto large=read_properties(trail_cursor,lookup,"trail",0);
        check(large.size()==1 && large[0].key.empty() && large[0].key_index==UINT32_MAX &&
              large[0].values.size()==774 && Json(large)[0]["key_index"]==UINT32_MAX && targets(large).empty(),
              "Large vector trail or null key provenance was lost");
        trail.resize(18);rejected=false;
        try {assets::Cursor bad(trail);read_properties(bad,lookup,"trail",0);}
        catch(const std::exception &){rejected=true;}
        check(rejected,"Large truncated collection allocated or parsed without bytes");
        bytes.clear();
        put<unsigned>(bytes, 1);
        put<std::uint8_t>(bytes, 2); put<unsigned>(bytes, 3); put<std::uint8_t>(bytes, 2);
        put<unsigned>(bytes, 7); put<unsigned>(bytes, 1); put<std::uint8_t>(bytes, 2);
        put<Id>(bytes, 0); put<unsigned>(bytes, 4);
        assets::Cursor model_cursor(bytes);
        auto model = read_properties(model_cursor, [](unsigned n) {
            return n == 3 ? std::string("model_id") : std::string("common-model");
        }, "model-partition", 17);
        check(model[0].values[0].text == "common-model" && Json(model)[0]["values"][0]["text"] == "common-model",
              "Scalar model string was not decoded and transported");
        p = {model[0], prop("dynamic_entity_id", 26, 17, {123}), prop("arbitrary_counter", 26, 17, {456}),
             prop("related_map_var_list", 8, 17, {0})};
        p.back().values[0].text = "puzzle-stage";
        refs = relations(7, p);
        check(refs.size() == 3 && refs[1]["target_namespace"] == "dynamic-streaming" &&
              refs[1]["control_candidate"] == false && targets(p).empty(),
              "Dynamic model reference became a control or arbitrary UInt64 became an entity");
        Json fact_meta = {{"scene_id", "any-scene"}, {"mechanism_graph", {{"relations", refs}}}};
        auto fact_plan = mechanisms::support_query_plan(fact_meta);
        check(fact_plan.requests.empty(),"Unverified ordinary reference entered the runtime poller");
        fact_meta["mechanism_graph"]["nodes"]=Json::array({{{"id",refs.back().at("source")},
            {"capabilities",std::vector{mechanisms::component_capability(
                "Beyond.Gameplay.Core.PaintingScrollComponent","fixture-native-component")}}}});
        fact_plan = mechanisms::support_query_plan(fact_meta);
        check(fact_plan.requests.size() == 1 && fact_plan.requests[0].string_key == "puzzle-stage" &&
              fact_plan.definitions.empty(), "Related fact was lost or invented a geometry completion predicate");
        Json scripted = {{"entity_id", nullptr}, {"script_id", Id(42200020001)}, {"slot_id", 0u}};
        auto key = marker_key(scripted);
        check(key && key != script_key(42200020001, 1) && key != script_key(42200020002, 0),
              "Script slot identity collided with another script/slot");
        scripted["slot_id"] = "invalid";
        check(!marker_key(scripted), "Invalid slot text became slot zero");
        // Production query planning consumes graph controls, not proximity or
        // the UI's display lines. Unresolved event/dependency edges stay inert.
        Json metadata = {{"scene_id", "test"}, {"mechanisms", {
            {{"entity_id", "900"}, {"kind", "door"}, {"position", {10,0,2}}, {"template_id", "int_door_common02"},
             {"capabilities",std::vector<mechanisms::Capability>{mechanisms::component_capability(
                 "Beyond.Gameplay.Core.InteractiveDoorCommonComponent","fixture-native-component")}}},
            {{"entity_id", "901"}, {"kind", "switch"}, {"position", {3,0,2}}, {"template_id", "int_switch_wuling"},
             {"capabilities",std::vector<mechanisms::Capability>{mechanisms::component_capability(
                 "Beyond.Gameplay.Core.InteractiveSwitchCommonNoElectricComponent","fixture-native-component")}}}}},
            {"mechanism_graph", {{"schema", 2}, {"relations", {
                {{"source", 901}, {"target", 900}, {"relation", "control"}, {"resolved", true}},
                {{"source", 900}, {"target", 901}, {"relation", "dependency"}, {"resolved", true}}
            }}}}};
        auto plan = mechanisms::query_plan(metadata, 1);
        check(plan->door_controls == std::vector<std::pair<Id, Id>>{{901, 900}}, "Generic graph lost or invented control");
        metadata["mechanism_graph"]["schema"]=1;
        check(mechanisms::query_plan(metadata,1)->door_controls==plan->door_controls,"Schema migration dropped authored controls");
        metadata["mechanism_graph"]["schema"]=2;
        auto snapshot = mechanisms::interpret(*plan, {}, 1100);
        check(snapshot->controls.size() == 1 && snapshot->controls[0].can_activate == mechanisms::TriState::unknown,
              "Authored control should be retained without inventing unread runtime prerequisites");
        metadata["mechanism_graph"]["relations"][0]["conditions"] = conditions({prop("target_state", 3, 84, {0})});
        plan = mechanisms::query_plan(metadata, 1);
        check(mechanisms::interpret(*plan, {}, 1100)->controls[0].can_activate == mechanisms::TriState::unknown,
              "Authored closing command was planned as opening");
        metadata["mechanisms"].push_back({{"entity_id", "902"}, {"kind", "puzzle"},
            {"position", {5,0,2}}, {"template_id", "any-puzzle"},
            {"capabilities",std::vector<mechanisms::Capability>{mechanisms::component_capability(
                "Beyond.Gameplay.Core.PaintingScrollComponent","fixture-native-component")}}});
        plan = mechanisms::query_plan(metadata, 1);
        check(plan->requests.size() == 2 && plan->inspection_requests.size() == 1 && plan->definitions.contains(902) &&
              mechanisms::interpret(*plan, {}, 1100)->controls.size() == 1,
              "Common interaction acquisition skipped puzzles or invented an unlocking action");
        mechanisms::InteractionSiteObservation sites;
        sites.entity_id = 9007199254740993ull;
        mechanisms::InteractionSiteCandidate site;
        site.identity = "observed-button"; site.operation_kind = "button";
        site.world_anchor = {{2,3,4}}; site.world_radius = 2;
        site.geometry_verified = true;
        site.leader_in_trigger_now = false;
        sites.candidates.push_back(site);
        auto transport = Json::from_cbor(Json::to_cbor(mechanisms::interaction_json(sites)));
        check(transport["entity_id"] == 9007199254740993ull &&
              transport["candidates"][0]["leader_in_trigger_now"] == false &&
              transport["candidates"][0]["locked"].is_null() &&
              transport["candidates"][0]["usable_for_approach"] == false,
              "Interaction diagnostics lost identity, confused distance with lock, or promoted geometry to access");
        sites.sampled_ms=site.sampled_ms=1000;
        sites.player_sample_is_main_character=true;sites.nav_origin_verified=true;
        sites.player_body_offset={{0,.4f,0}};
        site.world_anchor={{2,.4f,2}};site.world_rotation={{0,0,0,1}};site.shape="sphere";
        site.bound_to_trigger=site.action_bound_to_core=true;
        site.action_method="OpenManualUI";site.action_owner="GenericManualComponent";
        site.requested_operation_component=site.operation_component_type="GenericManualComponent";
        site.operation_component_uid=101;
        site.trigger_enabled=site.component_enabled=site.initialized=site.started=site.condition_succeeded=true;
        site.released=site.locked=site.interactive_direction_check=site.player_direction_check=false;
        sites.candidates={site};
        auto regions=mechanisms::interaction_regions(sites,1100,"OpenManualUI","GenericManualComponent");
        check(regions.size()==1 && mechanisms::contains(regions[0],{2,0,2}) &&
              !mechanisms::contains(regions[0],{2,4,2}), "Actual body sample was not mapped to the correct navigation floor");
        check(mechanisms::interaction_regions(sites,1100,"DifferentAction","GenericManualComponent").empty(),
              "Any button on the same entity became the required operation");
        auto other_operation=site;other_operation.identity="secondary-component-button";
        other_operation.action_owner=other_operation.requested_operation_component=
            other_operation.operation_component_type="SecondaryManualComponent";
        other_operation.operation_component_uid=202;other_operation.world_anchor={{20,.4f,2}};
        sites.candidates.push_back(other_operation);
        auto secondary_regions=mechanisms::interaction_regions(sites,1100,"OpenManualUI","SecondaryManualComponent");
        check(secondary_regions.size()==1 && secondary_regions[0].identity==other_operation.identity &&
              mechanisms::contains(secondary_regions[0],{20,0,2}) && !mechanisms::contains(secondary_regions[0],{2,0,2}),
              "Same-named actions merged separate components' operation areas");
        sites.candidates.back().operation_component_type="GenericManualComponent";
        check(mechanisms::interaction_regions(sites,1100,"OpenManualUI","SecondaryManualComponent").empty(),
              "An action owner borrowed another component's trigger dictionary");
        sites.candidates.back()=other_operation;sites.candidates.back().action_bound_to_core=false;
        check(mechanisms::interaction_regions(sites,1100,"OpenManualUI","SecondaryManualComponent").empty(),
              "Unbound or multicast operation delegate authorized a region");
        sites.candidates={site};
        sites.nav_origin_verified=false;
        check(mechanisms::interaction_regions(sites,1100,"OpenManualUI","GenericManualComponent").empty(),
              "Unverified body/feet mapping supplied an interaction witness");
        sites.nav_origin_verified=true;
        site.shape="polyline";site.world_bounds_min={{0,0,0}};site.world_bounds_max={{4,3,4}};
        site.world_polygons={{{0,1,0},{4,1,0},{4,1,1},{0,1,1}},{{0,1,1},{1,1,1},{1,1,4},{0,1,4}}};
        sites.candidates={site};
        regions=mechanisms::interaction_regions(sites,1100,"OpenManualUI","GenericManualComponent");
        check(regions.size()==1 && mechanisms::contains(regions[0],{.5f,0,3}) &&
              mechanisms::contains(regions[0],{3,0,.5f}) && !mechanisms::contains(regions[0],{3,0,3}) &&
              !mechanisms::contains(regions[0],{.5f,3,3}),
              "Polygon trigger union became its bounding box or lost body-centre height");
        auto roundtrip=Json(regions[0]).get<mechanisms::InteractionRegion>();
        check(roundtrip==regions[0],"Polygon operation region changed during replay transport");
        std::cout << "Generic typed properties, precedence, references, events, identities and policy passed\n";
        return 0;
    } catch (const std::exception &e) { std::cerr << e.what() << '\n'; return 1; }
}
