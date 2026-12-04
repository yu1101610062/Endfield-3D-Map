#include "policy.hpp"
#include <iostream>
using namespace endfield_map::mechanisms;
namespace {
void check(bool ok, const char *message) { if (!ok) throw std::runtime_error(message); }
Observation loaded(const Definition &d, std::string type, int value) {
    Observation o;
    o.id=d.request.id; o.sampled_ms=1000; o.data_valid=true; o.actual_template=d.request.template_id;
    o.entity_loaded=true; o.entity_disabled=false; o.entity_released=false; o.server_destroyed=false;
    o.root_locked_gameplay=false; o.root_locked_progress=false; o.root_original_locked=false;
    o.root_completely_uninteractable=false; o.info_locked_gameplay=false; o.progress_condition_present=false;
    o.logic_initialized=true; o.logic_started=true; o.logic_released=false;
    o.logic_hidden=false; o.logic_paused=false; o.logic_can_interact=true;
    o.component_type="Beyond.Gameplay.Core."+type; o.logic_state=value; o.entity_property_state=value;
    return o;
}
}
int main() {
    try {
        Definition bridge{{100,"bridge","int_rainbow_mushroom_25m"},{10,20,30}};
        auto o=loaded(bridge,"RainbowMushroomComponent",0);
        auto get=[&](const Observation &x){return classify(bridge,x,29286495,1100);};
        auto s=get(o);
        check(s.availability==Availability::closed && s.can_activate==TriState::yes && s.permanent_unlock,
              "Closed bridge must expose actual usable control");
        o.root_locked_progress=true; s=get(o);
        check(s.availability==Availability::closed && s.can_activate==TriState::no,"Locked control may not open bridge");
        o.logic_state=1; o.entity_property_state=1; o.logic_can_interact=false; s=get(o);
        check(s.availability==Availability::open,"Interaction lock must not erase expanded bridge");
        o.server_state=0;
        check(get(o).availability==Availability::unknown,"Conflicting state sources must remain unknown");
        o.server_state.reset(); o.sampled_ms=1;
        check(classify(bridge,o,29286495,7000).availability==Availability::unknown,"Expired state accepted");
        o.sampled_ms=1000;
        check(classify(bridge,o,29286496,1100).availability==Availability::unknown,"Unverified resource version accepted");
        o.actual_template="different";
        check(get(o).availability==Availability::unknown,"Mismatched entity accepted");
        o=loaded(bridge,"RainbowMushroomTimeLimited",1); o.expanded=true;
        check(get(o).availability==Availability::unknown && !get(o).permanent_unlock,"Timed bridge promised permanent access");
        o=loaded(bridge,"RainbowMushroomComponent",0); o.progress_condition_present=true; o.progress_condition_passes.reset();
        check(get(o).can_activate==TriState::unknown,"Unknown progress condition accepted");
        o.progress_condition_passes=false;
        check(get(o).can_activate==TriState::no,"Failed progress condition accepted");
        o=loaded(bridge,"RainbowMushroomComponent",0); o.logic_initialized=false;
        check(get(o).can_activate==TriState::unknown,"Uninitialized component allowed activation");
        o=loaded(bridge,"RainbowMushroomComponent",1); o.server_destroyed=true;
        check(get(o).availability==Availability::blocked,"Destroyed bridge accepted");
        o={}; o.id=100; o.sampled_ms=1000; o.actual_template=bridge.request.template_id; o.data_valid=true;
        o.entity_loaded=false;
        check(get(o).availability==Availability::unknown,"Unloaded entity assumed closed");
        o.server_state=1;
        check(get(o).availability==Availability::open,"Persistent verified bridge state ignored");

        Definition lift{{200,"lift","int_lifter_map02_wulingtech_02"},{}};
        auto l=loaded(lift,"LifterCoreComponent",0); l.lift_max_floor=2; l.available_list={{1,1}};
        check(classify(lift,l,29286495,1100).availability==Availability::open,"Floor zero misclassified as closed");
        auto moving=l; moving.logic_can_interact=false; moving.lift_moving=true;
        moving.logic_state=1; moving.entity_property_state=1;
        auto stopped=classify(lift,l,29286495,1100), travelling=classify(lift,moving,29286495,1100);
        check(travelling.availability==Availability::open && travelling.can_activate==stopped.can_activate,
              "Lift motion or unavailable current-floor interaction must not change connectivity");
        l.available_list={{1,0}};
        auto partial=classify(lift,l,29286495,1100);
        check(partial.availability==Availability::open && !stops_open(partial,{0,1}),"Unavailable floor accepted");
        l.lift_max_floor=3; l.available_list={{1,1,0}};
        partial=classify(lift,l,29286495,1100);
        check(stops_open(partial,{0,1}) && !stops_open(partial,{0,2}),"Unrelated locked floor disabled usable lift journey");
        l.lift_max_floor=2;
        l.available_list={{1,1}}; l.server_available_list={{0,1}};
        check(classify(lift,l,29286495,1100).availability==Availability::unknown,"Conflicting lift floors accepted");
        l.server_available_list.reset(); l.available_list.reset();
        check(classify(lift,l,29286495,1100).availability==Availability::unknown,"Missing lift restrictions accepted");
        Definition jump{{300,"jump","int_jump_mushroom"},{}};
        auto j=loaded(jump,"JumpMushroomComponent",1);
        check(classify(jump,j,29286495,1100).availability==Availability::open,"Usable jump ignored");
        j.entity_is_locked=true;
        check(classify(jump,j,29286495,1100).availability!=Availability::open,"Locked jump accepted");
        Definition rope{{400,"rope","int_rope_port_ver2"},{4,5,6}};
        Definition bottom{{401,"rope","int_rope_port__bottom_ver2"},{4,1,6}};
        QueryPlan plan; plan.scene="test"; plan.generation=4; plan.version=29286495;
        for(auto &d:{bridge,rope,bottom}) { plan.requests.push_back(d.request); plan.definitions.emplace(d.request.id,d); }
        std::vector<Observation> rows{loaded(bridge,"RainbowMushroomComponent",0),
            loaded(rope,"InteractiveVerticalRopeComponent",0),loaded(bottom,"InteractiveVerticalRopeComponent",0)};
        auto a=interpret(plan,rows,1100);
        check(a->controls.size()==2 && a->controls[0].position.x==10 && a->controls[1].position.y==5,
              "Controls must use real bridge body/upper rope position, never bottom rope endpoint");
        for(auto &r:rows) r.sampled_ms=1200;
        auto b=interpret(plan,rows,1300,a.get());
        check(b->revision==a->revision,"Timestamp-only poll triggered semantic revision");
        rows[0].logic_state=1; rows[0].entity_property_state=1;
        b=interpret(plan,rows,1300,a.get());
        check(b->revision==a->revision+1,"State change failed to invalidate route");
        std::cout << "mechanism policy tests passed\n";
        return 0;
    } catch(const std::exception &e) { std::cerr<<e.what()<<'\n'; return 1; }
}
