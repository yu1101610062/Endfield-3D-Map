#include "manual_transports.hpp"
#include "mechanisms/authoring.hpp"
#include "mechanisms/capability.hpp"
#include <bit>
#include <iostream>
using namespace endfield_map::assets;
namespace {
namespace m=endfield_map::mechanisms;
void check(bool ok,const char *s){if(!ok)throw std::runtime_error(s);}
Json cap(const char *name){return m::component_capability(name,"fixture-native-component");}
Json property(const char *key,unsigned type,unsigned component,std::initializer_list<std::uint64_t> values) {
    Json list=Json::array();for(auto v:values)list.push_back({{"bits",v},{"string_index",UINT32_MAX-1}});
    return {{"key",key},{"type",type},{"component",component},{"layer","template"},{"source","fixture"},{"values",list}};
}
std::uint64_t bits(float value){return std::bit_cast<std::uint32_t>(value);}
Json button(std::uint64_t script,unsigned slot,float x) {
    return {{"id",m::authoring::script_key(script,slot)},{"script_id",script},{"slot_id",slot},
        {"parsed",true},{"template_complete",true},{"template_id","unrelated-display-style"},
        {"position",{x,0,0}},{"rotation",{0,0,0}},{"scale",{1,1,1}},
        {"capabilities",Json::array({cap("Beyond.Gameplay.Core.CommonSwitchComponent")})},
        {"component_inventory",Json::array({{{"component","Beyond.Gameplay.Core.CommonSwitchComponent"},{"component_index",84}},
            {{"component","Beyond.Gameplay.Core.TriggerObserverComponent"},{"component_index",0}}})},
        {"properties",Json::array({property("is_do_once",1,84,{0}),property("shape",3,0,{2}),
            property("radius",5,0,{bits(1.2f)}),property("center",11,0,{0,bits(.2f),0}),
            property("interactive_direction_check",1,0,{0}),property("player_direction_check",1,0,{0})})}};
}
Scene fixture() {
    Scene scene;scene.id="arbitrary-scene";
    NavigationFace f;f.count=4;f.points={Point{-1,0,-1},Point{1,0,-1},Point{1,0,1},Point{-1,0,1}};
    Connection link{"platform",500};link.platform_motion="callable_waypoints";link.points={{0,0,0},{20,0,0}};
    link.platform_state_indices={3,4};link.platform_decks={{f},{f}};
    for(auto &p:link.platform_decks[1][0].points)p.x+=20;
    scene.connections={link};
    auto dock=[](unsigned slot,float x){return Json::array({slot,{{"fields",{{"slotId",slot},{"enterCheckOnGround",true},
        {"exitShapeStartIndex",-1},{"triggerCountLimit",0},{"triggerOnPole",false},
        {"shapeList",Json::array({{{"shapeType",1},{"position",{x,1,0}},{"rotation",{0,0,0}},{"size",{4,4,4}}}})}}}}});};
    scene.mechanism_graph={{"schema",2},{"nodes",Json::array({{{"id",500},{"capabilities",Json::array({cap("Beyond.Gameplay.Core.ManualMovePlatformComponent")})}},
        button(17000,21,-4),button(17000,44,24)})},
        {"scripts",Json::array({{{"script_id",17000},{"source","installed-script-resource"},{"complete",true},
            {"brief_complete",true},{"brief",{{"scriptId",17000},{"refWorldEntityIdList",{500}}}},
            {"triggerVolumes",Json::array({dock(4,0),dock(9,20)})}}})}};
    return scene;
}
}
int main(){try {
    auto scene=fixture();bind_manual_transports(scene);auto &link=scene.connections.front();
    check(link.platform_legs==std::vector<std::array<int,2>>({{0,1},{1,0}}) && link.platform_access.size()==2,
          "Exclusive script platform failed to bind two distinct shores");
    check(link.platform_access[0].operation_id!=link.platform_access[1].operation_id &&
        link.platform_access[0].id!=link.platform_access[0].operation_id &&
        link.platform_access[0].from==0 && link.platform_access[1].from==1,
        "One operation opened both platform directions");
    check(link.platform_access[0].regions.empty() && link.platform_access[0].operation_region.at("radius").get<float>()>1 &&
        link.platform_access[0].operation_region.at("space")=="world-player-body",
        "Dock box was mistaken for a button interaction region");
    const auto ids=std::array{link.platform_access[0].operation_id,link.platform_access[1].operation_id};
    bind_manual_transports(scene);check(scene.connections[0].platform_access[0].operation_id==ids[0],"Unstable operation identity");
    auto bad=fixture();bad.mechanism_graph["scripts"][0]["brief_complete"]=false;bind_manual_transports(bad);
    check(bad.connections[0].platform_legs.empty(),"Nearest controls invented an ownership reference");
    bad=fixture();bad.mechanism_graph["nodes"].push_back({{"id",501},{"capabilities",Json::array({cap("Beyond.Gameplay.Core.ManualMovePlatformComponent")})}});
    bad.mechanism_graph["scripts"][0]["brief"]["refWorldEntityIdList"].push_back(501);bind_manual_transports(bad);
    check(bad.connections[0].platform_legs.empty(),"Missing geometry for second platform bypassed ownership ambiguity");
    bad=fixture();bad.mechanism_graph["nodes"][1]["script_id"]=17001;bind_manual_transports(bad);
    check(bad.connections[0].platform_legs.empty(),"Foreign-script control unlocked departure");
    bad=fixture();bad.mechanism_graph["nodes"][1]["position"]={10,0,0};bind_manual_transports(bad);
    check(bad.connections[0].platform_access.empty(),"Ambiguous middle control picked nearest end");
    bad=fixture();bad.mechanism_graph["nodes"][1]["properties"][0]["values"][0]["bits"]=1;bind_manual_transports(bad);
    check(bad.connections[0].platform_access.empty(),"One-shot operation became callable return journey");
    bad=fixture();bad.mechanism_graph["nodes"][1]["properties"][4]["values"][0]["bits"]=1;bind_manual_transports(bad);
    check(bad.connections[0].platform_access.empty(),"Unresolved direction constraint became unrestricted sphere");
    bad=scene;bad.mechanism_graph["scripts"][0]["brief_complete"]=false;bind_manual_transports(bad);
    check(!bad.mechanism_graph["nodes"][0]["capabilities"][0]["predicates"].contains("manual_transport_binding"),
          "Failed rebind retained old platform eligibility");
    std::cout<<"Manual script ownership, directional operations and authored trigger regions passed\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
