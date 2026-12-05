#include "manual_transports.hpp"
#include "mechanisms/authoring.hpp"
#include "mechanisms/capability.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <map>
#include <set>

namespace endfield_map::assets {
namespace {
namespace a=mechanisms::authoring;
using Id=std::uint64_t;
Point point(const Json &v) {
    Point p;
    if(v.is_array() && v.size()==3)p={v.at(0),v.at(1),v.at(2)};
    else if(v.is_object())p={v.at("x"),v.at("y"),v.at("z")};
    else throw std::runtime_error("invalid-manual-point");
    require(std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z),"nonfinite-manual-point");return p;
}
Json vector(Point p){return Json::array({p.x,p.y,p.z});}
Point rotate(Point p,Point e) {
    constexpr double rad=3.14159265358979323846/180;
    double c=std::cos(e.z*rad),s=std::sin(e.z*rad);
    p={float(c*p.x-s*p.y),float(s*p.x+c*p.y),p.z};
    c=std::cos(e.x*rad);s=std::sin(e.x*rad);
    p={p.x,float(c*p.y-s*p.z),float(s*p.y+c*p.z)};
    c=std::cos(e.y*rad);s=std::sin(e.y*rad);
    return {float(c*p.x+s*p.z),p.y,float(-s*p.x+c*p.z)};
}
float dot(Point a,Point b){return a.x*b.x+a.y*b.y+a.z*b.z;}
float distance(Point a,Point b){return std::hypot(a.x-b.x,a.y-b.y,a.z-b.z);}
bool inside(const DoorVolume &v,Point p,float margin=0) {
    p={p.x-v.center.x,p.y-v.center.y,p.z-v.center.z};
    for(auto axis:v.axes){const auto length=std::sqrt(dot(axis,axis));
        if(length<=0 || std::abs(dot(p,axis))>length*(length+margin))return false;}
    return true;
}
std::vector<mechanisms::Capability> caps(const Json &node) {
    return node.value("capabilities",std::vector<mechanisms::Capability>{});
}
bool semantic(const Json &node,std::string_view name){return mechanisms::has_semantic(caps(node),name);}
std::optional<unsigned> component_index(const Json &node,std::string_view type) {
    std::optional<unsigned> out;
    for(const auto &c:node.at("component_inventory"))if(c.value("component","")==type) {
        if(out || !c.contains("component_index") || !c.at("component_index").is_number_integer() ||
           c.at("component_index").get<std::int64_t>()<0)return {};
        out=c.at("component_index").get<unsigned>();
    }
    return out;
}
a::Properties scope(const Json &node,unsigned index) {
    a::Properties out;
    for(const auto &j:node.at("properties"))if(j.at("component")==index) {
        a::Property p;p.component=index;p.key=j.at("key");p.type=j.at("type");
        p.source=j.value("source","");p.layer=j.value("layer","");
        for(const auto &v:j.at("values"))p.values.push_back({v.at("bits").get<Id>(),v.value("string_index",0u),{}});
        out.push_back(std::move(p));
    }
    return out;
}
std::optional<bool> boolean(const a::Properties &p,std::string_view key) {
    auto v=a::unique(p,key);if(!v || v->type!=1 || v->values.size()!=1 || v->values[0].bits>1)return {};
    return v->values[0].bits!=0;
}
Json operation_region(const Json &node) {
    // Same native overlap formula as the live reader: Root TRS(local centre),
    // max scaled radius. No player body-to-feet offset is baked into this shape.
    const auto index=component_index(node,"Beyond.Gameplay.Core.TriggerObserverComponent");
    if(!index)return Json::object();
    const auto props=scope(node,*index);
    if(a::integer(props,"shape")!=2 || boolean(props,"interactive_direction_check")!=false ||
       boolean(props,"player_direction_check")!=false)return Json::object();
    const auto center=a::points(props,"center");const auto radius=a::unique(props,"radius");
    if(center.size()!=1 || !radius || radius->type!=5 || radius->values.size()!=1)return Json::object();
    auto r=std::bit_cast<float>(std::uint32_t(radius->values[0].bits));
    const auto pos=point(node.at("position")),rotation=point(node.at("rotation")),scale=point(node.at("scale"));
    if(!std::isfinite(r) || r<=0 || scale.x<=0 || scale.y<=0 || scale.z<=0)return Json::object();
    r*=std::max({scale.x,scale.y,scale.z});if(r>5)return Json::object();
    const auto c=rotate({center[0].x*scale.x,center[0].y*scale.y,center[0].z*scale.z},rotation);
    return {{"shape","sphere"},{"center",vector({pos.x+c.x,pos.y+c.y,pos.z+c.z})},{"radius",r},
        {"space","world-player-body"},{"source","authored-trigger-observer"},
        {"component","Beyond.Gameplay.Core.TriggerObserverComponent"},{"direction_checks",false}};
}
void references(const Json &record,std::set<Id> &out) {
    for(auto field:{"refWorldEntityIdList","interactiveActiveRiskEntityIdList"})if(record.contains(field)) {
        const auto &ids=record.at(field);require(ids.is_array(),"invalid-script-world-references");
        for(const auto &id:ids){const auto value=id.get<Id>();if(value)out.insert(value);}
    }
}
struct Dock {unsigned slot=0;DoorVolume region;Json source;};
std::vector<Dock> docks(const Json &script) {
    std::vector<Dock> out;std::set<unsigned> slots;
    for(const auto &pair:script.at("triggerVolumes")) {
        const auto slot=pair.at(0).get<unsigned>();const auto &wrapper=pair.at(1);
        const auto &j=wrapper.contains("fields")?wrapper.at("fields"):wrapper;
        require(slots.insert(slot).second && j.at("slotId")==slot,"duplicate-or-foreign-dock-slot");
        if(j.value("enterCheckOnGround",false)!=true || j.value("triggerOnPole",true)!=false ||
           j.value("triggerCountLimit",-1)!=0 || j.value("exitShapeStartIndex",0)!=-1)continue;
        const auto &shapes=j.at("shapeList");if(!shapes.is_array() || shapes.size()!=1)continue;
        const auto &shape=shapes.front();if(shape.value("shapeType",0)!=1)continue;
        const auto size=point(shape.at("size")),euler=point(shape.at("rotation"));
        if(size.x<=0 || size.y<=0 || size.z<=0 || std::max({size.x,size.y,size.z})>30)continue;
        Dock d;d.slot=slot;d.source=shape;d.region.center=point(shape.at("position"));
        d.region.axes={rotate({size.x*.5f,0,0},euler),rotate({0,size.y*.5f,0},euler),rotate({0,0,size.z*.5f},euler)};
        out.push_back(std::move(d));
    }
    return out;
}
bool matches(const Dock &dock,const std::vector<NavigationFace> &faces) {
    for(const auto &face:faces) {
        Point c{};if(face.count<3 || face.count>face.points.size())continue;
        for(unsigned i=0;i<face.count;++i){const auto p=face.points[i];c.x+=p.x;c.y+=p.y;c.z+=p.z;}
        c={c.x/face.count,c.y/face.count,c.z/face.count};if(inside(dock.region,c,.1f))return true;
    }
    return false;
}
}
void bind_manual_transports(Scene &scene,const Cancel &cancel) {
    auto &graph=scene.mechanism_graph;
    Json diagnostics={{"schema",1},{"bound",Json::array()},{"unknown",Json::array()}};
    if(!graph.contains("nodes") || !graph.contains("scripts")){graph["manual_transports"]=std::move(diagnostics);return;}
    std::map<Id,Json*> nodes;std::set<Id> occupied,platform_ids;
    for(auto &n:graph["nodes"]) {
        const auto id=n.at("id").get<Id>();occupied.insert(id);
        require(nodes.emplace(id,&n).second,"duplicate-manual-node-identity");
        if(semantic(n,"callable_waypoints")) {
            platform_ids.insert(id);
            for(auto &c:n["capabilities"])if(c.value("semantic","")=="callable_waypoints")
                c["predicates"].erase("manual_transport_binding");
        }
    }
    for(const auto &s:scene.supports)occupied.insert(s.id);
    for(const auto &e:scene.effects)occupied.insert(e.id);
    std::map<Id,std::vector<const Json*>> owners;
    for(const auto &script:graph["scripts"])try {
        if(!script.value("complete",false))continue;
        std::set<Id> refs;references(script,refs);
        if(script.value("brief_complete",false)) {
            const auto &brief=script.at("brief");require(brief.at("scriptId")==script.at("script_id"),"foreign-script-brief");
            references(brief,refs);
        }
        std::vector<Id> platforms;for(auto id:refs)if(platform_ids.contains(id))platforms.push_back(id);
        // A script referring to multiple moving bodies cannot be disambiguated
        // by choosing whichever happens to be closest to its controls.
        if(platforms.size()==1)owners[platforms.front()].push_back(&script);
        else if(!platforms.empty())diagnostics["unknown"].push_back({{"script",script.at("script_id")},{"reason","multiple-referenced-platforms"}});
    }catch(const std::exception &e){diagnostics["unknown"].push_back({{"reason",e.what()}});}
    for(auto &link:scene.connections) {
        if(link.kind!="platform" || link.platform_motion!="callable_waypoints")continue;
        cancellation(cancel);link.platform_access.clear();link.platform_legs.clear();
        try {
            require(nodes.contains(link.source) && owners[link.source].size()==1,"manual-platform-script-owner-unconfirmed");
            // More than two destinations require an explicit per-command
            // destination contract; a single local call must not grant all pairs.
            require(link.points.size()==2 && link.platform_decks.size()==2 && link.platform_state_indices.size()==2 &&
                link.platform_state_indices[0]>=0 && link.platform_state_indices[1]>=0 &&
                link.platform_state_indices[0]!=link.platform_state_indices[1],"manual-multistop-command-unconfirmed");
            const auto &script=*owners.at(link.source).front();const Id script_id=script.at("script_id");
            const auto volumes=docks(script);std::array<const Dock*,2> selected{};
            for(int stop=0;stop<2;++stop)for(const auto &dock:volumes)if(matches(dock,link.platform_decks[stop])) {
                require(!selected[stop],"ambiguous-platform-docking-region");selected[stop]=&dock;
            }
            require(selected[0] && selected[1] && selected[0]!=selected[1],"distinct-platform-docks-unconfirmed");
            std::array<std::vector<ManualPlatformAccess>,2> endpoints;
            for(auto &[id,node]:nodes) {
                if(node->value("script_id",Id{})!=script_id || !semantic(*node,"target_state_action"))continue;
                require(node->value("parsed",false) && node->value("template_complete",false),"incomplete-script-control");
                const auto slot=node->at("slot_id").get<unsigned>();
                require(a::script_key(script_id,slot)==id,"script-control-identity-mismatch");
                std::string component;
                for(const auto &cap:caps(*node))if(mechanisms::usable_declaration(cap) && cap.semantic=="target_state_action") {
                    require(component.empty(),"ambiguous-script-control-component");component=cap.component;
                }
                const auto index=component_index(*node,component);require(index.has_value(),"script-control-scope-unconfirmed");
                const auto props=scope(*node,*index);
                for(auto target:a::targets(props))require(target==link.source,"script-control-has-other-explicit-target");
                require(boolean(props,"is_do_once")==false,"one-shot-script-control-unconfirmed");
                auto region=operation_region(*node);require(!region.empty(),"script-control-operation-region-unconfirmed");
                const auto position=point(node->at("position"));int departure=-1;
                for(int stop=0;stop<2;++stop) {
                    const auto &dock=selected[stop]->region;
                    // Identity was established above. The bounded geometric
                    // test selects a side; no global nearest-button search.
                    if(distance(position,dock.center)>10 || std::abs(position.y-dock.center.y)>4 || inside(dock,position))continue;
                    require(departure<0,"control-overlaps-both-dock-approaches");departure=stop;
                }
                require(departure>=0,"script-control-not-at-a-platform-shore");
                ManualPlatformAccess access;access.id=id;access.script_id=script_id;access.slot_id=slot;
                access.from=departure;access.to=1-departure;access.position=position;
                access.operation_id=manual_transport_operation_id(link.source,id,link.platform_state_indices[access.from],link.platform_state_indices[access.to]);
                require(!occupied.contains(access.operation_id),"manual-operation-id-collision");
                access.operation_component=component;access.operation_region=std::move(region);
                access.binding="script-owned-exclusive-platform-and-distinct-docks";access.source=script.at("source");
                endpoints[departure].push_back(std::move(access));
            }
            require(!endpoints[0].empty() && !endpoints[1].empty(),"manual-platform-needs-distinct-shore-controls");
            auto &platform=*nodes.at(link.source);
            Json binding={{"schema",1},{"platform",link.source},{"script_id",script_id},
                {"state_indices",link.platform_state_indices},{"legs",Json::array({{0,1},{1,0}})},
                {"source",script.at("source")},{"authority","configuration-association"}};
            for(auto &cap:platform["capabilities"])if(cap.value("semantic","")=="callable_waypoints")
                cap["predicates"]["manual_transport_binding"]=binding;
            for(int stop=0;stop<2;++stop) {
                link.platform_legs.push_back({stop,1-stop});
                for(auto &access:endpoints[stop]) {
                    occupied.insert(access.operation_id);
                    diagnostics["bound"].push_back({{"platform",link.source},{"button",access.id},{"operation",access.operation_id},
                        {"script_id",script_id},{"from",access.from},{"to",access.to},{"dock_slot",selected[stop]->slot},
                        {"dock_region",selected[stop]->source},{"authority","configuration-association"}});
                    link.platform_access.push_back(std::move(access));
                }
            }
        }catch(const std::exception &e) {
            link.platform_access.clear();link.platform_legs.clear();
            diagnostics["unknown"].push_back({{"platform",link.source},{"reason",e.what()}});
        }
    }
    graph["manual_transports"]=std::move(diagnostics);
}
}
