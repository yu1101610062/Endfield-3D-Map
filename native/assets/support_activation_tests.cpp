#include "support_activation.hpp"
#include <iostream>
#include <limits>
using namespace endfield_map::assets;
namespace {
struct Fixture {
    Bytes bytes=Bytes(4);
    template<class T>void put(size_t p,T v){std::memcpy(bytes.data()+p,&v,sizeof(v));}
    unsigned read(size_t p)const{unsigned v;std::memcpy(&v,bytes.data()+p,4);return v;}
    size_t alloc(size_t n){auto p=bytes.size();bytes.resize(p+n);return p;}
    size_t table(unsigned n){auto v=alloc(4+2*n),o=alloc(4+4*n);put<std::uint16_t>(v,4+2*n);
        put<std::uint16_t>(v+2,4+4*n);put<std::int32_t>(o,int(o-v));return o;}
    size_t field(size_t t,unsigned i){auto v=t-int(read(t));put<std::uint16_t>(v+4+2*i,4+4*i);return t+4+4*i;}
    void ref(size_t p,size_t target){put<unsigned>(p,unsigned(target-p));}
    size_t array(size_t t,unsigned i,unsigned n,size_t stride){auto p=alloc(4+n*stride);put<unsigned>(p,n);ref(field(t,i),p);return p+4;}
};
Bytes init_blob(){
    Fixture f;auto top=f.table(8);f.put<unsigned>(0,unsigned(top));
    auto blobs=f.array(top,7,1,4),blob=f.table(5);f.ref(blobs,blob);
    f.put<unsigned>(f.field(blob,1),1);
    auto components=f.array(blob,3,1,8);f.put<unsigned>(components,(64u<<16)|21u);
    auto wrapper=f.table(1);f.ref(f.field(blob,4),wrapper);
    auto names=f.array(wrapper,0,64,1);constexpr char name[]="same-chunk-local-name";
    std::memcpy(f.bytes.data()+names,name,sizeof(name));return f.bytes;
}
Bytes main_rows(bool unbounded=false){
    Fixture f;auto top=f.table(4);f.put<unsigned>(0,unsigned(top));f.put<unsigned>(f.field(top,0),100);
    auto rows=f.array(top,3,1,4),grid=f.table(34);f.ref(rows,grid);f.put<unsigned>(f.field(grid,0),25);
    auto ecs=f.array(grid,9,2,36);
    for(unsigned i=0;i<2;++i){f.put<unsigned>(ecs+36*i,101);f.put<unsigned>(ecs+36*i+4,0);f.put<unsigned>(ecs+36*i+32,7+i);
        f.put<float>(ecs+36*i+8,i?1000.f:300.f);f.put<float>(ecs+36*i+16,64.f);
        f.put<float>(ecs+36*i+20,unbounded?0.f:i?10.f:200.f);}
    return f.bytes;
}
struct ActivationOptions {
    unsigned root_type=15, root_state=0, scene_state=0, logic_state=0, visible_state=0, extra_type=99;
    std::int32_t default_load=1;
    std::uint64_t logic_id=0x123456789abULL;
    bool with_id=true, with_script=true, extra_component=false, skip_load=false, activity=false, duplicate_id=false;
};
Bytes controlled_rows(ActivationOptions o={}){
    Fixture f;auto top=f.table(4);f.put<unsigned>(0,unsigned(top));f.put<unsigned>(f.field(top,0),100);
    auto rows=f.array(top,3,1,4),grid=f.table(55);f.ref(rows,grid);f.put<unsigned>(f.field(grid,0),25);
    auto index=[&](size_t p,unsigned type,unsigned element){
        f.put<unsigned>(p+4,type);f.put<unsigned>(p+8,25);f.put<unsigned>(p+12,element);};
    auto group=[&](size_t p,unsigned type,unsigned count){index(p,type,0);f.put<unsigned>(p+16,count);f.put<unsigned>(p+20,count);};
    auto ecs=f.array(grid,9,1,36);f.put<unsigned>(ecs,101);f.put<unsigned>(ecs+32,7);
    auto state=f.array(grid,12,1,88);group(state,7,1);
    f.put<unsigned>(state+24,o.scene_state);f.put<unsigned>(state+28,o.logic_state);
    f.put<std::int32_t>(state+36,-1);
    if(o.visible_state){auto visible=f.array(grid,3,1,4);f.put<unsigned>(visible,o.visible_state);group(state+40,49,1);}
    auto resource=f.array(grid,32,1,132);group(resource,10,1);
    f.put<std::uint8_t>(resource+124,o.skip_load?1:0);
    auto root=f.array(grid,33,1,84);f.put<unsigned>(root,o.root_type);f.put<unsigned>(root+4,o.root_state);
    unsigned count=1+unsigned(o.with_script)+unsigned(o.with_id)+unsigned(o.extra_component)+unsigned(o.activity)+unsigned(o.duplicate_id);
    group(root+8,1,count);auto comps=f.array(grid,5,count,16);unsigned cursor=0;
    // Script before ID deliberately exercises order-independent identity binding.
    if(o.with_script){index(comps+16*cursor++,29,0);auto script=f.array(grid,31,1,4);f.put<std::int32_t>(script,o.default_load);}
    index(comps+16*cursor++,30,0);
    if(o.with_id){index(comps+16*cursor++,15,0);auto id=f.array(grid,17,1,16);f.put<std::uint64_t>(id,o.logic_id);}
    if(o.duplicate_id)index(comps+16*cursor++,15,0);
    if(o.extra_component)index(comps+16*cursor++,o.extra_type,0);
    if(o.activity){index(comps+16*cursor++,54,0);auto active=f.array(grid,54,1,32);group(active,1,1);}
    return f.bytes;
}
struct PrefabOptions {
    ActivationOptions control;
    Point position{11,22,33},rotation{10,30,0},scale{2,3,4},bound_center{64,9999,64};
    float bound_radius=1;
    std::uint64_t path_hash=0xfedcba9876543210ULL;
    unsigned model_count=1;
    bool duplicate_owner=false,mutually_exclusive=false;
};
Bytes prefab_rows(PrefabOptions o={}) {
    Fixture f;f.bytes=controlled_rows(o.control);
    const size_t top=f.read(0);
    auto a=f.field(top,3),vec=a+f.read(a),grid=vec+4+f.read(vec+4);
    auto index=[&](size_t p,unsigned type,unsigned element){
        f.put<unsigned>(p+4,type);f.put<unsigned>(p+8,25);f.put<unsigned>(p+12,element);};
    auto group=[&](size_t p,unsigned type,unsigned element,unsigned count){
        index(p,type,element);f.put<unsigned>(p+16,count);f.put<unsigned>(p+20,count);};
    auto old_state_ref=f.field(grid,12),old_state=old_state_ref+f.read(old_state_ref)+4;
    std::array<std::uint8_t,88> ecs_state;
    std::memcpy(ecs_state.data(),f.bytes.data()+old_state,ecs_state.size());
    auto extra=o.duplicate_owner || o.mutually_exclusive;
    auto states=f.array(grid,12,extra?3:2,88);
    std::memcpy(f.bytes.data()+states,ecs_state.data(),ecs_state.size());
    group(states+88,5,0,o.mutually_exclusive?1:o.model_count);
    f.put<unsigned>(states+88+24,o.control.scene_state);
    f.put<unsigned>(states+88+28,o.control.logic_state);
    f.put<std::int32_t>(states+88+36,-1);
    // Both resource kinds share the same visibility lists and loading root.
    std::memcpy(f.bytes.data()+states+88+40,ecs_state.data()+40,48);
    if(extra){group(states+176,5,o.mutually_exclusive?1:0,1);f.put<std::int32_t>(states+176+36,-1);
        if(o.mutually_exclusive)f.put<unsigned>(states+176+28,2);}
    auto rc_ref=f.field(grid,32),rc=rc_ref+f.read(rc_ref)+4;group(rc,10,0,extra?3:2);
    auto models=f.array(grid,7,o.model_count,104);
    auto point=[&](size_t p,Point v){f.put<float>(p,v.x);f.put<float>(p+4,v.y);f.put<float>(p+8,v.z);};
    for(unsigned i=0;i<o.model_count;++i){auto p=models+104*i;
        f.put<std::uint64_t>(p,0x8877665544332211ULL+i);f.put<std::uint64_t>(p+8,0x1122334455667788ULL);
        point(p+16,o.position);point(p+28,o.rotation);point(p+40,o.scale);
        f.put<std::uint64_t>(p+64,o.path_hash+i);point(p+72,o.bound_center);f.put<float>(p+84,o.bound_radius);}
    return f.bytes;
}
void check(bool v,const char *m){if(!v)throw std::runtime_error(m);}
}
int main(){try{
    const std::map<std::string,Bytes> main={{"authored-main",main_rows()}};const auto init=init_blob();
    auto first=dynamic_activation("any-scene",main,init,101,7);
    auto second=dynamic_activation("any-scene",main,init,101,8);
    const auto name="same-chunk-local-name";
    check(first.at(name).at("provenance").value("ecs_index",99)==0,
          "Another SceneIndex made the first chunk/blob ambiguous");
    check(second.at(name).at("provenance").value("ecs_index",99)==1,
          "Second SceneIndex borrowed the first stream's owner");
    check(first.at(name).at("activation")!=second.at(name).at("activation"),
          "Support deduplication lost its authored stream identity");
    check(first.at(name).at("activation").at("kind")=="unknown",
          "A unique ECS source invented a missing activation owner");
    auto missing=dynamic_activation("any-scene",main,init,101,9);
    check(!missing.at(name).at("provenance").contains("ecs_index"),
          "Missing stream fell back to a neighbouring SceneIndex");
    Json diagnostics;auto selected=dynamic_chunks_for_grids(main,{{0,0}},diagnostics);
    check(selected==std::set<DynamicChunkKey>{{7,101}},
          "Visibility selection used centre-only or map-name/index assumptions");
    selected=dynamic_chunks_for_grids({{"authored-main",main_rows(true)}},{{0,0}},diagnostics);
    check(selected.size()==2,"Unknown visibility bounds silently excluded real chunks");
    check(intersects_level_grids({-.5f,-10000,1},{-.01f,10000,2},{{-1,0}}) &&
          !intersects_level_grids({-.5f,-10000,1},{-.01f,10000,2},{{0,0}}),
          "World grid selection rounded negative coordinates or clipped height");
    auto decode=[&](ActivationOptions o){return dynamic_activation("unrelated-scene",
        {{"authored-main",controlled_rows(o)}},init,101,7).at(name).at("activation");};
    ActivationOptions options;auto script=decode(options);
    check(script.at("kind")=="all" && script.at("predicates").size()==1,
          "Script resource loading predicate was not decoded");
    const auto predicate=script.at("predicates").at(0);
    check(predicate.at("kind")=="script_control" && predicate.at("logic_id")==options.logic_id &&
          predicate.at("default_load")==true && predicate.at("default_load_value")==1,
          "Script loading predicate lost its full logic identity or authored default");
    check(predicate.value("runtime_scope","")=="default-resource-no-activity",
          "Resolved resource did not certify the resident script interpretation scope");
    check(script.at("root_control").at("kind")=="resource_control" &&
          script.at("root_control").at("logic_id")==options.logic_id &&
          script.at("root_control").value("runtime_scope","")=="default-resource-group",
          "Default resource group did not expose its exact engine control identity");
    for(auto value:{0,2,-1}){options.default_load=value;auto off=decode(options);
        check(off.at("kind")=="all" && off.at("predicates").at(0).at("default_load")==false,
              "Script default treated a non-one value as enabled or as current state");}
    options={};options.logic_id=0xfedcba9876543210ULL;
    check(decode(options).at("predicates").at(0).at("logic_id")==options.logic_id,
          "Script identity was truncated or tied to an example map");
    auto unknown=[&](ActivationOptions o){auto unresolved=decode(o);check(unresolved.at("kind")=="unknown",
        "Script controller incorrectly opened an unresolved resource variant");
        for(const auto &p:unresolved.at("predicates"))check(!p.contains("runtime_scope"),
            "Unresolved resource claimed a safe resident script interpretation scope");};
    options={};options.with_id=false;unknown(options);
    options={};options.logic_id=0;unknown(options);
    options={};options.with_script=false;unknown(options);
    options={};options.extra_component=true;unknown(options);
    options={};options.activity=true;unknown(options);
    options={};options.scene_state=2;unknown(options);
    options={};options.logic_state=2;unknown(options);
    options={};options.root_state=2;unknown(options);
    options={};options.visible_state=2;unknown(options);
    options={};options.skip_load=true;unknown(options);
    options={};options.root_type=14;unknown(options);
    options={};options.root_type=7;options.with_script=false;options.with_id=false;
    check(decode(options).at("kind")=="always","Uncontrolled resource behavior changed");
    // Native loading systems, rather than a map/component whitelist, evaluate
    // mission gates and future root controls. Static unknown alone never opens.
    for(auto root_type:{14u,187u}) {
        options={};options.root_type=root_type;options.with_script=false;
        options.extra_component=true;options.extra_type=25;
        auto generic=decode(options);
        check(generic.at("kind")=="unknown" && generic.contains("root_control"),
              "Unknown controller was either statically opened or denied engine evaluation");
    }
    options={};options.activity=true;
    check(decode(options).contains("root_control"),
          "Client loading control could not evaluate an authored activity gate");
    auto no_root_control=[&](ActivationOptions o){check(!decode(o).contains("root_control"),
        "Root loading alone was allowed to select unverified geometry or identity");};
    options={};options.with_id=false;no_root_control(options);
    options={};options.logic_id=0;no_root_control(options);
    options={};options.duplicate_id=true;no_root_control(options);
    options={};options.scene_state=1;no_root_control(options);
    options={};options.logic_state=1;no_root_control(options);
    options={};options.root_state=1;no_root_control(options);
    options={};options.visible_state=1;no_root_control(options);
    options={};options.skip_load=true;no_root_control(options);
    options={};options.extra_component=true;options.extra_type=35;no_root_control(options);
    Json prefab_diagnostics;
    auto prefabs=[&](PrefabOptions o,const std::set<Coord>* scope=nullptr,std::string_view scene="synthetic-world-z"){
        return dynamic_prefab_support_models(scene,{{"independent-main",prefab_rows(o)}},scope,prefab_diagnostics);};
    PrefabOptions model;auto parsed=prefabs(model);
    check(parsed.size()==1 && parsed[0].at("activation").at("root_control").at("logic_id")==model.control.logic_id,
          "Prefab resource did not use the shared controller identity");
    check(parsed[0].at("grid")==25 && parsed[0].at("index")==0 && parsed[0].at("path_hash")==model.path_hash &&
          parsed[0].at("position")==Json::array({11,22,33}) && parsed[0].at("rotation")==Json::array({10,30,0}) &&
          parsed[0].at("scale")==Json::array({2,3,4}),"Prefab model identity or authored transform changed");
    check(parsed[0].at("provenance").at("scene")=="synthetic-world-z" &&
          parsed[0].at("provenance").at("resource_state_index")==1,
          "Prefab provenance was inferred from an example map or borrowed the ECS resource group");
    auto ecs=dynamic_activation("synthetic-world-z",{{"independent-main",prefab_rows(model)}},init,101,7);
    check(ecs.at(name).at("activation").at("root_control")==parsed[0].at("activation").at("root_control"),
          "ECS and prefab resources on one root used different loading semantics");
    model.control.logic_id=0xabcdeffedcba9876ULL;
    check(prefabs(model,nullptr,"another-scene")[0].at("activation").at("root_control").at("logic_id")==model.control.logic_id,
          "Prefab root ID was truncated or tied to the initial scene");
    model={};model.model_count=2;parsed=prefabs(model);
    check(parsed.size()==2 && parsed[0].at("resource_group")==parsed[1].at("resource_group") &&
          parsed[0].at("index")!=parsed[1].at("index"),"Models did not retain a shared authored resource group");
    model.mutually_exclusive=true;parsed=prefabs(model);
    check(parsed.size()==2 && parsed[0].at("activation").contains("root_control") &&
          !parsed[1].at("activation").contains("root_control") && parsed[1].at("activation").at("kind")=="unknown",
          "Loaded root incorrectly opened a mutually exclusive prefab resource state");
    model={};model.duplicate_owner=true;parsed=prefabs(model);
    check(parsed.size()==1 && parsed[0].at("activation").at("kind")=="unknown" &&
          !parsed[0].at("activation").contains("root_control") && prefab_diagnostics.at("ambiguous_owners")==1,
          "Model duplicate ownership was silently merged or emitted twice");
    auto unsafe_model=[&](PrefabOptions o){auto r=prefabs(o);check(r.size()==1 &&
        r[0].at("activation").at("kind")=="unknown" && !r[0].at("activation").contains("root_control"),
        "Prefab geometry acquired permissive root control without verified resource conditions");};
    model={};model.control.extra_component=true;model.control.extra_type=35;unsafe_model(model);
    model={};model.control.scene_state=1;unsafe_model(model);
    model={};model.control.logic_state=1;unsafe_model(model);
    model={};model.control.visible_state=1;unsafe_model(model);
    model={};model.control.root_state=1;unsafe_model(model);
    model={};model.control.duplicate_id=true;unsafe_model(model);
    model={};model.control.skip_load=true;unsafe_model(model);
    const std::set<Coord> scope{{0,0}};
    model={};model.bound_center={150,50000,64};model.bound_radius=30;
    check(prefabs(model,&scope).size()==1,"Prefab broadphase used position-only selection or clipped height");
    model.bound_center={500,0,500};model.bound_radius=1;
    check(prefabs(model,&scope).empty() && prefab_diagnostics.at("outside_scope")==1,
          "Known disjoint prefab visibility bounds ignored LevelConfig spatial scope");
    model.bound_radius=0;
    check(prefabs(model,&scope).size()==1 && prefab_diagnostics.at("unbounded")==1,
          "Unknown prefab bounds silently omitted a candidate");
    model.bound_radius=std::numeric_limits<float>::quiet_NaN();
    check(prefabs(model,&scope).size()==1,"Nonfinite prefab visibility bounds omitted a candidate");
    model={};model.scale.x=0;
    check(prefabs(model).empty() && prefab_diagnostics.at("invalid_models")==1,
          "Malformed model transform failed to isolate its diagnostic");
    std::cout<<"Authored SceneIndex activation isolation passed\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
