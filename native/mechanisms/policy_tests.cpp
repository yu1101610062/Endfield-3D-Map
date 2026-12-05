#include "policy.hpp"
#include "support_policy.hpp"
#include <iostream>
using namespace endfield_map::mechanisms;
namespace assets=endfield_map::assets;
namespace {
void check(bool ok, const char *message) { if (!ok) throw std::runtime_error(message); }
Observation loaded(const Definition &d, std::string type, int value) {
    Observation o;
    o.id=d.request.id; o.resolved_entity_id=d.request.id;
    o.sampled_ms=1000; o.data_valid=true; o.actual_template=d.request.template_id;
    o.entity_loaded=true; o.entity_disabled=false; o.entity_released=false; o.server_destroyed=false;
    o.root_locked_gameplay=false; o.root_locked_progress=false; o.root_original_locked=false;
    o.root_completely_uninteractable=false; o.info_locked_gameplay=false; o.progress_condition_present=false;
    o.logic_initialized=true; o.logic_started=true; o.logic_released=false;
    o.logic_hidden=false; o.logic_paused=false; o.logic_can_interact=true;
    o.component_type="Beyond.Gameplay.Core."+type; o.logic_state=value; o.entity_property_state=value;
    return o;
}
void access_policy_tests() {
    Definition button{{1200,"anything","fixture-independent-lift-button"},{}};
    button.request.capabilities={component_capability(
        "Beyond.Gameplay.Core.InteractiveLifterButtonComponent","fixture-component-program")};
    QueryPlan plan;plan.scene="access-scene";plan.generation=7;
    plan.definitions.emplace(button.request.id,button);plan.inspection_requests.push_back(button.request);
    Snapshot base;base.scene=plan.scene;base.generation=plan.generation;base.revision=41;
    auto good=loaded(button,"InteractiveLifterButtonComponent",0);
    good.entity_is_locked=false;
    good.logic_can_interact=false;good.lift_moving=true;
    auto snapshot=[&](const std::vector<Observation> &rows,std::uint64_t now=1100) {
        return with_access_states(base,plan,rows,now);
    };
    auto availability=[&](const Observation &row,std::uint64_t now=1100) {
        auto result=snapshot({row},now);
        check(result->devices.size()==1,"Independent access was not included in the snapshot");
        return result->devices.front().availability;
    };
    auto open=snapshot({good});
    check(open->devices.size()==1 && open->devices[0].availability==Availability::open &&
          open->devices[0].can_activate==TriState::unknown && !open->devices[0].permanent_unlock &&
          !open->devices[0].manual_puzzle && open->controls.empty(),
          "An eligible lift button became a permanent control or required transient CanInteract");
    check(open->revision==base.revision,"Access composition calculated an intermediate revision");
    auto bad=good;bad.entity_is_locked=true;
    auto closed=snapshot({bad});
    check(closed->devices[0].availability==Availability::closed && !same_semantics(*open,*closed),
          "Independent button lock was ignored or failed to change route semantics");
    bad=good;bad.entity_is_locked.reset();
    check(availability(bad)==Availability::unknown,"Missing button lock became false");
    check(snapshot({})->devices[0].availability==Availability::unknown,"Missing button sample opened access");
    check(availability(good,8000)==Availability::unknown,"Expired button eligibility was reused");
    check(availability(good,900)==Availability::unknown,"Future button observation was accepted");
    bad=good;bad.resolved_entity_id=button.request.id+1;
    check(availability(bad)==Availability::unknown,"Different resolved entity supplied button eligibility");
    bad=good;bad.actual_template="another-template";
    check(availability(bad)==Availability::unknown,"Different template supplied button eligibility");
    bad=good;bad.component_type="Beyond.Gameplay.Core.CommonSwitchComponent";
    check(availability(bad)==Availability::unknown,"An unrelated primary core supplied access eligibility");
    bad=good;bad.root_locked_progress.reset();
    check(availability(bad)==Availability::unknown,"Missing root progression lock opened access");
    bad=good;bad.root_locked_progress=true;
    check(availability(bad)==Availability::closed,"Known root progression lock opened access");
    bad=good;bad.progress_condition_present=true;bad.progress_condition_passes.reset();
    check(availability(bad)==Availability::unknown,"Unknown progress prerequisite opened access");
    bad.progress_condition_passes=false;
    check(availability(bad)==Availability::closed,"Failed progress prerequisite opened access");
    bad.progress_condition_passes=true;
    check(availability(bad)==Availability::open,"Confirmed progress prerequisite blocked access");
    bad=good;bad.server_is_locked=true;
    check(availability(bad)==Availability::closed,"Known server button lock was ignored");
    bad=good;bad.logic_started.reset();
    check(availability(bad)==Availability::unknown,"Unknown component lifecycle opened access");
    bad=good;bad.entity_loaded=false;
    check(availability(bad)==Availability::unknown,"Streamed-out button eligibility was invented");
    check(snapshot({good,good})->devices[0].availability==Availability::unknown,
          "Multiple identity samples were silently combined for access");

    auto secondary=good;
    ComponentObservation component=static_cast<const ComponentObservation&>(good);
    component.requested_component=component.component_type;
    component.component_found=true;component.component_sampled_ms=1000;
    secondary.components={component};secondary.component_type="UnrelatedPrimaryCore";
    secondary.logic_started=false;
    check(availability(secondary)==Availability::open,"Real secondary button component was ignored");
    secondary.components[0].component_sampled_ms=1;
    check(availability(secondary,6100)==Availability::unknown,"Stale secondary button component was reused");
    secondary.components={component,component};
    check(availability(secondary)==Availability::unknown,"Duplicate secondary components opened access");

    auto script=button.request;script.script_id=445566;script.slot_id=12;
    script.id=authoring::script_key(script.script_id,script.slot_id);
    auto script_sample=good;script_sample.id=script.id;script_sample.resolved_entity_id=123456789;
    check(classify_access(script,&script_sample,1100).availability==Availability::open,
          "Exact script-local button identity was rejected");
    ++script.slot_id;
    check(classify_access(script,&script_sample,1100).availability==Availability::unknown,
          "Mismatched script slot supplied button eligibility");

    DeviceState lift;lift.id=button.request.id;lift.availability=Availability::open;
    lift.can_activate=TriState::yes;lift.permanent_unlock=true;lift.manual_puzzle=true;
    lift.raw_state=9;lift.available_stops={1,0,1};
    base.devices.push_back(lift);
    base.controls.push_back({77,lift.id,{},TriState::yes,true});
    auto collision=snapshot({good});
    check(collision->devices.size()==1 && collision->devices[0].availability==Availability::unknown &&
          collision->devices[0].can_activate==TriState::unknown && !collision->devices[0].permanent_unlock &&
          !collision->devices[0].manual_puzzle && collision->devices[0].raw_state==9 &&
          collision->devices[0].available_stops==std::vector<int>({1,0,1}) && collision->controls.empty(),
          "Access collision overwrote lift diagnostics or borrowed another device/control open state");
}
void manual_transport_policy_tests() {
    Definition platform{{5000,"style-only","new-platform-style"},{}};
    platform.request.capabilities={component_capability("Beyond.Gameplay.Core.ManualMovePlatformComponent","fixture")};
    platform.request.capabilities[0].predicates["manual_transport_binding"]={{"schema",1},{"platform",5000},
        {"script_id",9000},{"state_indices",{0,1}},{"legs",{{0,1},{1,0}}},{"source","fixture-script"},
        {"authority","configuration-association"}};
    QueryPlan plan;plan.scene="manual-test";plan.generation=5;plan.definitions.emplace(5000,platform);plan.requests.push_back(platform.request);
    std::vector<Observation> rows{loaded(platform,"ManualMovePlatformComponent",0)};
    for(unsigned side=0;side<2;++side) {
        Definition button{{authoring::script_key(9000,side+1),"unrelated-kind","new-button-style"},{float(side*20),0,0}};
        button.request.script_id=9000;button.request.slot_id=side+1;
        button.request.capabilities={component_capability("Beyond.Gameplay.Core.CommonSwitchComponent","fixture")};
        plan.definitions.emplace(button.request.id,button);plan.requests.push_back(button.request);
        auto o=loaded(button,"CommonSwitchComponent",0);o.resolved_entity_id=123000+side;
        o.logic_can_interact=false;o.switch_once=false;o.switch_requires_submission=false;o.switch_timed=false;
        o.interaction.sampled_ms=1000;o.interaction.nav_origin_verified=true;
        o.interaction.player_sample_is_main_character=true;o.interaction.player_body_offset=InteractionVector{0,.4f,0};
        rows.push_back(o);
        assets::ManualPlatformAccess access;access.id=button.request.id;access.script_id=9000;access.slot_id=side+1;
        access.from=side;access.to=1-side;access.position={float(side*20),0,0};
        access.operation_id=assets::manual_transport_operation_id(5000,access.id,side,1-side);
        access.binding="script-owned-exclusive-platform-and-distinct-docks";access.source="fixture-script";
        access.operation_component="Beyond.Gameplay.Core.CommonSwitchComponent";
        access.operation_region={{"shape","sphere"},{"center",{float(side*20),.2f,0.f}},{"radius",1.2f},
            {"source","authored-trigger-observer"},{"space","world-player-body"},{"direction_checks",false}};
        plan.manual_transports.push_back({5000,int(side),int(1-side),access});
    }
    auto snapshot=[&](const std::vector<Observation> &samples,std::uint64_t now=1100) {
        auto base=interpret(plan,samples,now);return with_manual_transport_states(*base,plan,samples,now);
    };
    auto state=[&](const Snapshot &s,int side)->const DeviceState& {
        const auto id=plan.manual_transports[side].access.operation_id;
        auto it=std::find_if(s.devices.begin(),s.devices.end(),[&](const auto &d){return d.id==id;});
        check(it!=s.devices.end(),"Missing directional manual operation state");return *it;
    };
    auto good=snapshot(rows);
    check(state(*good,0).availability==Availability::closed && state(*good,0).can_activate==TriState::yes &&
        state(*good,1).availability==Availability::closed && !state(*good,0).permanent_unlock &&
        good->controls.size()==2 && good->controls[0].target!=good->controls[1].target &&
        !good->controls[0].regions.empty() && contains(good->controls[0].regions.front(),{0,0,0}),
        "Manual access required proximity, borrowed the opposite button, or lacked a real feet region");
    auto moving=rows;moving[0].logic_state=1;moving[0].entity_property_state=1;
    moving[0].platform_current_index=0;moving[0].platform_target_index=1;moving[0].lift_moving=true;
    check(same_semantics(*good,*snapshot(moving)),"Platform pose changed directional operation eligibility");
    auto bad=rows;bad[1].root_locked_progress=true;
    auto locked=snapshot(bad);check(state(*locked,0).availability==Availability::blocked &&
        state(*locked,1).can_activate==TriState::yes,"One shore lock disabled both directions or was ignored");
    bad=rows;bad[1].root_locked_progress.reset();
    check(state(*snapshot(bad),0).availability==Availability::unknown,"Missing manual prerequisite became unlocked");
    bad=rows;bad[1].actual_template="wrong";
    check(state(*snapshot(bad),0).availability==Availability::unknown,"Wrong-template button supplied an operation");
    bad=rows;bad[1].resolved_entity_id=0;
    check(state(*snapshot(bad),0).availability==Availability::unknown,"Unresolved script slot supplied an operation");
    check(state(*snapshot(rows,8000),0).availability==Availability::unknown,"Stale manual eligibility was reused");
    bad=rows;bad[1].interaction.player_body_offset.reset();
    check(state(*snapshot(bad),0).can_activate==TriState::yes,"A recent independent main-character body sample was ignored");
    bad[2].interaction.player_body_offset.reset();
    auto unmapped=snapshot(bad);
    check(state(*unmapped,0).availability==Availability::unknown && unmapped->controls.size()==2 && unmapped->controls[0].regions.empty(),
          "Missing body sample invented a feet trigger or deleted the configured operation");
    bad=rows;bad[0].root_locked_gameplay=true;
    check(state(*snapshot(bad),0).availability==Availability::blocked && state(*snapshot(bad),1).availability==Availability::blocked,
          "Locked platform allowed a shore operation");
    bad=rows;bad.push_back(rows[1]);
    check(state(*snapshot(bad),0).availability==Availability::unknown,"Duplicate script sample supplied operation identity");
    bad=rows;
    InteractionSiteCandidate alternate;alternate.sampled_ms=1000;alternate.action_bound_to_core=true;
    alternate.action_owner="Beyond.Gameplay.Core.CommonSwitchComponent";alternate.condition_failed=true;
    alternate.trigger_enabled=false;alternate.component_enabled=true;
    bad[1].interaction.candidates={alternate};
    check(state(*snapshot(bad),0).can_activate==TriState::yes,"Disabled alternate option blocked manual platform call");
    bad[1].interaction.candidates[0].trigger_enabled=true;
    check(state(*snapshot(bad),0).availability==Availability::blocked,"Known failure of the sole enabled option was ignored");
    alternate.trigger_enabled=true;alternate.condition_failed=false;alternate.locked=false;
    bad[1].interaction.candidates.push_back(alternate);
    check(state(*snapshot(bad),0).can_activate==TriState::yes,"Failed sibling option masked an eligible enabled alternative");
    bad=rows;bad[1]=Observation{};
    auto streamed=snapshot(bad);
    check(state(*streamed,0).availability==Availability::unknown && streamed->controls.size()==2 &&
          streamed->controls[0].can_activate==TriState::unknown && !streamed->controls[0].regions.empty(),
          "Unloaded shore control lost its configured reference operation or was promoted to confirmed");
    bad[0].root_locked_gameplay=true;
    check(state(*snapshot(bad),0).availability==Availability::blocked,
          "Missing shore sample masked a known platform lock as unknown");
    bad=rows;bad[0]=Observation{};bad[1].root_locked_progress=true;
    check(state(*snapshot(bad),0).availability==Availability::blocked,
          "Missing platform sample masked a known shore lock as unknown");
    bad=rows;bad[1].interaction.player_body_offset=InteractionVector{0,.8f,0};
    check(!manual_transport_body_offset(bad,1100),"Conflicting current character mappings were silently combined");
    bad=rows;
    check(!manual_transport_body_offset(bad,1601),"A previous character mapping escaped the 500ms freshness window");
}
}
int main() {
    try {
        access_policy_tests();
        manual_transport_policy_tests();
        Definition bridge{{100,"bridge","int_rainbow_mushroom_25m"},{10,20,30}};
        bridge.request.capabilities={component_capability("Beyond.Gameplay.Core.RainbowMushroomComponent","fixture-component-definition")};
        Observation distant; distant.id=100; distant.sampled_ms=1000;
        distant.level_identity_matches=true; distant.level_template=bridge.request.template_id;
        distant.map_var_binding_verified=true; distant.map_var_state=1;
        check(classify(bridge,distant,1100).availability==Availability::open,"Verified resident bridge state ignored");
        distant.level_identity_matches=false;
        check(classify(bridge,distant,1100).availability==Availability::unknown,"Missing resident identity granted access");
        distant.level_identity_matches=true; distant.map_var_binding_verified=false;
        check(classify(bridge,distant,1100).availability==Availability::unknown,"Unverified map variable granted access");
        distant.map_var_binding_verified=true; distant.server_state=0;
        check(classify(bridge,distant,1100).availability==Availability::unknown,"Conflicting resident state accepted");
        distant.server_state.reset();
        Definition far_lift{{100,"lift","int_lifter"},{}};
        distant.level_template=far_lift.request.template_id;
        check(classify(far_lift,distant,1100).availability==Availability::unknown,"Unloaded lift floor implies unrestricted access");
        using endfield_map::assets::Json;
        Json predicate={{"kind","map_var"},{"map_id","test-world"},{"key",574},
                        {"compare","eq"},{"value",1},{"control_load",true}};
        Json condition={{"kind","all"},{"predicates",Json::array({predicate})}};
        MapVarObservation variable; variable.request=*support_request(predicate);variable.sampled_ms=1000;
        variable.synced=true;variable.found=true;variable.value=1;
        check(support_availability(condition,{variable},1100)==Availability::open,"Confirmed load predicate ignored");
        condition["predicates"][0]["value"]=0;
        check(support_availability(condition,{variable},1100)==Availability::closed,"Mutually exclusive support became active");
        condition["predicates"][0]["value"]=1; variable.synced=false;
        check(support_availability(condition,{variable},1100)==Availability::unknown,"Unsynced default map value accepted");
        variable.synced=true;
        check(support_availability(condition,{variable},8000)==Availability::unknown,"Expired map state accepted");
        condition["predicates"][0].erase("map_id");
        check(support_availability(condition,{variable},1100)==Availability::unknown,"Unresolved map identity accepted");
        Json meta={{"supports",Json::array({{{"id",1},{"activation",{{"kind","all"},{"predicates",Json::array({predicate})}}}},
                                             {{"id",2},{"activation",{{"kind","all"},{"predicates",Json::array({predicate})}}}}})}};
        check(support_query_plan(meta).requests.size()==1,"Shared map variable polled per mesh instance");
        // Script-controlled resources share one runtime root across many mesh
        // instances. Names/coordinates/map numbers do not establish presence.
        Json scripted={{"kind","script_control"},{"logic_id",std::uint64_t{0x100000055ULL}},
                       {"default_load",true},{"default_load_value",1},
                       {"runtime_scope","default-resource-no-activity"}};
        Json scripted_condition={{"kind","all"},{"predicates",Json::array({scripted})}};
        Json scripted_meta={{"scene_id","arbitrary-scene"},{"supports",Json::array({
            {{"id",11},{"activation",scripted_condition}},{{"id",12},{"activation",scripted_condition}}})}};
        const auto surface_script_plan=support_query_plan(scripted_meta);
        check(surface_script_plan.resources.size()==1 && surface_script_plan.requests.empty(),
              "Shared script control was queried per mesh");
        const auto &scripted_bound=surface_script_plan.definitions.at(11);
        check(support_availability(scripted_bound,{},1100)==Availability::unknown,
              "Authored default was mistaken for the current script state");
        ResourceObservation resource;
        resource.request=surface_script_plan.resources.front();resource.sampled_ms=1000;
        resource.scene_valid=true;resource.scene_matches=true;resource.identity_matches=true;
        resource.script_registered=true;resource.script_enabled=true;resource.loaded=true;
        resource.script_requires_default_scope=false;
        auto resource_state=[&](const ResourceObservation &r) {
            return support_availability(scripted_bound,{},1100,{r});
        };
        check(resource_state(resource)==Availability::open,"Confirmed scripted surface omitted");
        resource.loaded=false;resource.script_registered=false;
        resource.script_requires_default_scope=true;
        check(resource_state(resource)==Availability::open,"Resident script state lost when geometry streamed out");
        auto unsupported_scope=scripted_bound;
        unsupported_scope["predicates"][0].erase("runtime_scope");
        check(support_availability(unsupported_scope,{},1100,{resource})==Availability::unknown,
              "Resident raw scope bypassed unknown activity or resource controls");
        auto missing_scope=resource;missing_scope.script_requires_default_scope.reset();
        check(resource_state(missing_scope)==Availability::unknown,"Legacy raw enable granted effective load permission");
        resource.script_enabled=false;
        check(resource_state(resource)==Availability::closed,"Runtime disable ignored in favour of authored default");
        resource.script_enabled.reset();resource.loaded=true;
        check(resource_state(resource)==Availability::unknown,"Root residency implied every resource variant active");
        resource.script_enabled=true;resource.scene_matches=false;
        check(resource_state(resource)==Availability::unknown,"Another scene's script root enabled a surface");
        resource.scene_matches=true;resource.identity_matches=false;
        check(resource_state(resource)==Availability::unknown,"Reused runtime index enabled another logical root");
        resource.identity_matches=true;resource.sampled_ms=1;
        check(support_availability(scripted_bound,{},7000,{resource})==Availability::unknown,
              "Expired scripted state enabled a surface");
        resource.sampled_ms=1000;
        auto conflicting=resource;conflicting.script_enabled=false;
        check(support_availability(scripted_bound,{},1100,{resource,conflicting})==Availability::unknown,
              "Conflicting script observations silently enabled a surface");
        auto gated=scripted_bound;gated["predicates"].push_back(predicate);
        variable.synced=true;variable.value=0;
        check(support_availability(gated,{variable},1100,{resource})==Availability::closed,
              "Loaded root bypassed a mutually exclusive resource condition");
        gated["unsupported"]=Json::array({"visibility"});
        check(support_availability(gated,{variable},1100,{resource})==Availability::unknown,
              "Unparsed resource visibility was discarded");
        auto encoded=Json(resource).get<ResourceObservation>();
        check(encoded.request.logic_id==resource.request.logic_id && encoded.script_registered==false &&
              encoded.script_enabled==true && !encoded.logic_state,
              "Resource observation JSON lost 64-bit identity or unknown fields");
        Snapshot empty_supports;empty_supports.scene="arbitrary-scene";empty_supports.generation=4;
        auto supports_snapshot=with_support_states(empty_supports,surface_script_plan,{},1100,nullptr,{resource});
        check(supports_snapshot->devices.size()==2 && supports_snapshot->devices[0].availability==Availability::open &&
              supports_snapshot->devices[0].evidence=="client-script-support-load",
              "Script state did not reach support availability");
        resource.sampled_ms=1050;
        auto stable_supports=with_support_states(empty_supports,surface_script_plan,{},1150,supports_snapshot.get(),{resource});
        check(stable_supports->revision==supports_snapshot->revision,"Timestamp-only resource refresh restarted planning");
        // The client dispatcher handles root control behaviour independently
        // of the resource group's variant. Unknown root kinds can use a
        // verified dispatcher result; unknown group variants cannot.
        auto root_control=scripted_bound["predicates"][0];root_control["kind"]="resource_control";
        root_control["runtime_scope"]="default-resource-group";
        Json generic_condition={{"kind","unknown"},{"unsupported",Json::array({25,"root_type"})},
                                {"root_control",root_control}};
        resource.control_enabled=true;resource.control_requires_default_scope=false;resource.scene_visible=true;
        check(support_availability(generic_condition,{},1100,{resource})==Availability::open,
              "Verified common client control did not authorize an unknown root behaviour");
        resource.control_enabled=false;
        check(support_availability(generic_condition,{},1100,{resource})==Availability::closed,
              "Common runtime control ignored a closed mission/condition resource");
        resource.control_enabled=true;resource.loaded=false;
        check(support_availability(generic_condition,{},1100,{resource})==Availability::open,
              "Enabled remote root was mistaken for a permanently absent floor");
        auto bad_group=generic_condition;bad_group["root_control"].erase("runtime_scope");
        check(support_availability(bad_group,{},1100,{resource})==Availability::unknown,
              "Common root control bypassed unresolved resource-group variants");
        resource.scene_visible=false;
        check(support_availability(generic_condition,{},1100,{resource})==Availability::closed,
              "Condition-enabled but scene-hidden root was allowed");
        resource.scene_visible.reset();
        check(support_availability(generic_condition,{},1100,{resource})==Availability::unknown,
              "Missing runtime root visibility became visible");
        resource.scene_visible=true;
        auto conflicting_control=resource;conflicting_control.control_enabled=false;
        auto dual_source=scripted_bound;dual_source["root_control"]=root_control;
        check(support_availability(dual_source,{},1100,{resource,conflicting_control})==Availability::unknown,
              "Conflicting common control fell back to a permissive script default");
        Json generic_meta={{"scene_id","arbitrary-scene"},{"supports",Json::array({
            {{"id",11},{"activation",dual_source}},{{"id",12},{"activation",generic_condition}}})}};
        check(support_query_plan(generic_meta).resources.size()==1,
              "Common control and resident script fallback polled the same root twice");
        auto o=loaded(bridge,"RainbowMushroomComponent",0);
        auto get=[&](const Observation &x){return classify(bridge,x,1100);};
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
        check(classify(bridge,o,7000).availability==Availability::unknown,"Expired state accepted");
        o.sampled_ms=1000;
        // Go through production metadata parsing. A changed or absent build
        // number must leave valid observations and their safety checks intact.
        endfield_map::assets::Json metadata = {
            {"scene_id", "sample"},
            {"mechanisms", {{{"entity_id", "100"}, {"kind", "bridge"},
                             {"template_id", bridge.request.template_id}, {"capabilities",bridge.request.capabilities}, {"position", {10, 20, 30}}}}}};
        auto check_metadata = [&] {
            auto queries = query_plan(metadata, 4);
            auto result = interpret(*queries, {o}, 1100);
            check(result->devices.size() == 1 && result->devices[0].availability == Availability::open,
                  "Resource build changed the meaning of a known bridge");
            auto conflict = o;
            conflict.server_state = 0;
            check(interpret(*queries, {conflict}, 1100)->devices[0].availability == Availability::unknown,
                  "Resource metadata overrode conflicting state");
        };
        check_metadata();
        for (auto build : {1u, 40000000u, 0xffffffffu}) {
            metadata["resource_version"] = build;
            check_metadata();
        }
        auto unknown = loaded(bridge, "RainbowMushroomComponent", 2);
        check(get(unknown).availability == Availability::unknown && !get(unknown).permanent_unlock,
              "Unrecognized bridge state granted access");
        auto unidentified = bridge;
        unidentified.request.template_id.clear();
        check(classify(unidentified, loaded(unidentified, "RainbowMushroomComponent", 1), 1100).availability ==
                  Availability::unknown, "Empty template identity accepted");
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
        o.entity_property_state = 0;
        check(get(o).availability == Availability::unknown, "Conflicting unloaded bridge state accepted");
        o.entity_property_state.reset();
        o.component_type = "Beyond.Gameplay.Core.FutureBridgeComponent";
        check(get(o).availability == Availability::unknown, "Template overrode an unfamiliar component");

        Definition auto_platform{{810, "platform", "fixture-auto-rock"}, {}};
        auto auto_observed = loaded(auto_platform, "AutoMovePlatformComponent", 1);
        auto auto_state = [&] { return classify(auto_platform, auto_observed, 1100); };
        auto_observed.logic_can_interact = false; // Boarding an automatic carrier needs no button.
        check(auto_state().availability == Availability::open &&
                  auto_state().can_activate == TriState::unknown && !auto_state().permanent_unlock,
              "Enabled auto platform was treated as a floor or permanent switch");
        auto_observed.logic_state = auto_observed.entity_property_state = 0;
        check(auto_state().availability == Availability::closed && !auto_state().permanent_unlock,
              "Paused auto platform promised a motion connection");
        auto_observed.logic_state = auto_observed.entity_property_state = 2;
        check(auto_state().availability == Availability::unknown, "Unrecognized auto-platform state granted access");
        auto_observed = loaded(auto_platform, "AutoMovePlatformComponent", 1);
        auto_observed.root_locked_progress = true;
        check(auto_state().availability == Availability::unknown, "Locked auto platform granted access");
        auto_observed.root_locked_progress = false; auto_observed.logic_paused = true;
        check(auto_state().availability == Availability::unknown, "Paused component bypassed auto-platform state");
        auto_observed.logic_paused = false; auto_observed.server_state = 0;
        check(auto_state().availability == Availability::unknown, "Conflicting auto-platform state accepted");
        auto_observed.server_state.reset(); auto_observed.entity_loaded = false;
        check(auto_state().availability == Availability::unknown, "Unloaded auto-platform state proved operability");
        auto_observed = loaded(auto_platform, "InteractiveMovingPlatformComponent", 1);
        check(auto_state().availability == Availability::unknown, "Auto semantics leaked to a different platform core");
        Definition manual_platform{{811,"platform","new-state-driven-platform"},{}};
        manual_platform.request.capabilities={component_capability(
            "Beyond.Gameplay.Core.ManualMovePlatformComponent","fixture-state-driven-waypoints")};
        auto manual_observed=loaded(manual_platform,"ManualMovePlatformComponent",0);
        manual_observed.platform_current_index=0;manual_observed.platform_target_index=1;
        check(classify(manual_platform,manual_observed,1100).availability==Availability::unknown,
              "Manual waypoint indices invented a callable or repeating journey");

        Definition door{{900, "door", "int_door_wuling"}, {10, 0, 2}};
        door.request.capabilities={component_capability("Beyond.Gameplay.Core.InteractiveDoorCommonComponent","fixture-component-definition")};
        auto gate = loaded(door, "InteractiveDoorCommonComponent", 0);
        auto ds = classify(door, gate, 1100);
        check(ds.availability == Availability::closed && ds.can_activate == TriState::yes,
              "Common door closed state missing");
        auto unknown_door = loaded(door, "InteractiveDoorCommonComponent", 2);
        check(!classify(door, unknown_door, 1100).permanent_unlock, "New door state authorized a control");
        gate.progress_condition_present = true;
        gate.progress_condition_passes = false;
        ds = classify(door, gate, 1100);
        check(ds.availability == Availability::closed && ds.can_activate == TriState::no,
              "Failed door quest condition allowed opening");
        gate.logic_state = gate.entity_property_state = 1;
        gate.logic_can_interact = false;
        check(classify(door, gate, 1100).availability == Availability::open,
              "Locked interaction erased physically open door");
        gate.server_state = 0;
        check(classify(door, gate, 1100).availability == Availability::unknown,
              "Door server/client mismatch accepted");
        gate = loaded(door, "SpaceshipRoomDoorSystemComponent", 1);
        check(classify(door, gate, 1100).availability == Availability::unknown,
              "Spaceship unlocked state confused with open");
        gate = loaded(door, "InteractiveDoorCommonComponent", 0);
        gate.entity_loaded = false;
        gate.server_state = 1;
        gate.logic_state.reset();
        check(classify(door, gate, 1100).availability == Availability::unknown,
              "Unloaded unknown door component granted access");
        for (const auto &[template_id, model] : std::vector<std::pair<std::string, std::string>>{
                 {"int_door_common02", "int_door_v3_common02_postmodel"},
                 {"int_door_common03", "int_door_v3_common03_postmodel"},
                 {"int_door_wuling", "int_door_v3_common_postmodel"}}) {
            Definition actual{{902, "door", template_id}, {}};
            auto capability=component_capability("Beyond.Gameplay.Core.InteractCommonTwoStateComponent","fixture-model-state-binding");
            capability.runtime="navigation";
            capability.predicates={{"geometry_state_binding_verified",true},{"model",model},{"open_state",1},
                                   {"closed_state",0},{"open_view","on"},{"closed_view","off"}};
            actual.request.capabilities={capability};
            auto observed = loaded(actual, "InteractCommonTwoStateComponent", 0);
            observed.door_model = model;
            auto classify_actual = [&] { return classify(actual, observed, 1100); };
            check(classify_actual().availability == Availability::closed, "Observed closed door missed");
            observed.logic_state = observed.entity_property_state = 1;
            check(classify_actual().availability == Availability::unknown, "Missing model state granted access");
            observed.door_view_state = "off_to_on";
            observed.door_view_settled = false;
            check(classify_actual().availability == Availability::unknown, "Opening door granted early access");
            observed.door_view_state = "on";
            check(classify_actual().availability == Availability::unknown, "Queued model transition granted access");
            observed.door_view_settled = true;
            check(classify_actual().availability == Availability::open, "Settled open door ignored");
            observed.root_locked_progress = true;
            check(classify_actual().availability == Availability::open &&
                      classify_actual().can_activate == TriState::no,
                  "Interaction lock erased open door");
            observed.entity_property_state.reset();
            check(classify_actual().availability == Availability::unknown, "Core-only state treated as physical open");
            observed.entity_property_state = 1;
            observed.logic_state = 0;
            check(classify_actual().availability == Availability::unknown, "Conflicting door state allowed access");
            observed.entity_property_state = 0;
            observed.door_view_state = "on_to_off";
            observed.door_view_settled = false;
            check(classify_actual().availability == Availability::closed, "Closing door stayed traversable");
            observed.door_model = "unverified-model";
            check(classify_actual().availability == Availability::unknown, "Unverified model accepted by core name");
            observed.door_model=model;
            actual.request.capabilities[0].predicates["open_state"]=0;
            actual.request.capabilities[0].predicates["closed_state"]=1;
            actual.request.capabilities[0].predicates["open_view"]="clear";
            actual.request.capabilities[0].predicates["closed_view"]="opaque";
            observed.logic_state=observed.entity_property_state=0;
            observed.door_view_state="clear";observed.door_view_settled=true;
            check(classify_actual().availability==Availability::open,"Proved reverse state/view binding ignored");
            observed.door_view_state="on";
            check(classify_actual().availability==Availability::unknown,"Wrong settled view authorized reverse gate");
            observed.logic_state=observed.entity_property_state=1;
            check(classify_actual().availability==Availability::closed,"Reverse closing state stayed traversable");
            actual.request.capabilities[0].predicates["closed_state"]=0;
            check(classify_actual().availability==Availability::unknown,"Identical open/closed states accepted");
        }
        Definition button{{901, "switch", "int_switch_wuling"}, {3, 0, 2}};
        button.request.capabilities={component_capability("Beyond.Gameplay.Core.InteractiveSwitchCommonNoElectricComponent","fixture-component-definition")};
        QueryPlan dp;
        dp.scene = "test";
        dp.generation = 4;
        for (auto &d : {door, button}) {
            dp.requests.push_back(d.request);
            dp.definitions.emplace(d.request.id, d);
        }
        dp.door_controls = {{901, 900}};
        auto press = loaded(button, "InteractiveSwitchCommonNoElectricComponent", 0);
        gate = loaded(door, "InteractiveDoorCommonComponent", 0);
        auto interpret_door = [&] { return interpret(dp, {gate, press}, 1100); };
        check(interpret_door()->controls[0].can_activate == TriState::yes &&
                  interpret_door()->controls[0].permanent_unlock,
              "Authored ordinary door control requires an unnecessary server replay");
        check(interpret_door()->devices[0].availability == Availability::closed,
              "Planned switch action prematurely opened physical door");
        press.switch_once = true;
        press.switch_target_state = 1;
        press.switch_requires_submission = false;
        press.switch_timed = false;
        check(interpret_door()->controls[0].can_activate == TriState::yes,
              "Ordinary opening switch was not admitted");
        press.switch_requires_submission = true;
        check(interpret_door()->controls[0].can_activate != TriState::yes,
              "Unverified item submission promised open door");
        press.switch_requires_submission = false;
        press.switch_timed = true;
        check(interpret_door()->controls[0].can_activate != TriState::yes,
              "Timed switch promised permanent door opening");
        press.switch_timed = false;
        gate.progress_condition_present = true;
        gate.progress_condition_passes = false;
        check(interpret_door()->controls[0].can_activate == TriState::no,
              "Source switch bypassed target door lock");
        gate.progress_condition_passes = true;
        press.has_electric_power = false;
        check(interpret_door()->controls[0].can_activate == TriState::no,
              "Explicitly unpowered switch admitted");
        press = {};
        check(interpret_door()->controls[0].can_activate == TriState::unknown,
              "Missing switch observation authorized unknown unlock conditions");
        check(interpret(dp,{},1100)->controls[0].can_activate==TriState::unknown,
              "An authored link alone authorized opening an unobserved door");
        press=loaded(button,"InteractiveSwitchCommonNoElectricComponent",0);
        press.sampled_ms=1;
        check(interpret(dp,{gate,press},7001)->controls[0].can_activate==TriState::unknown,
              "Expired control observation kept a planned opening permission");
        press=loaded(button,"InteractiveSwitchCommonNoElectricComponent",0);press.id=999;
        check(interpret_door()->controls[0].can_activate==TriState::unknown,
              "Wrong control identity kept an authored opening permission");
        press=loaded(button,"InteractiveSwitchCommonNoElectricComponent",0);press.resolved_entity_id=999;
        check(interpret_door()->controls[0].can_activate==TriState::unknown,
              "A different resolved entity borrowed a switch identity");
        press=loaded(button,"InteractiveSwitchCommonNoElectricComponent",0);press.root_locked_progress.reset();
        check(interpret_door()->controls[0].can_activate==TriState::unknown,
              "An unread switch progress lock was treated as unlocked");
        press=loaded(button,"InteractiveSwitchCommonNoElectricComponent",0);gate.root_locked_progress.reset();
        check(interpret_door()->controls[0].can_activate==TriState::unknown,
              "An unread target progress lock was treated as unlocked");
        gate=loaded(door,"InteractiveDoorCommonComponent",0);
        press = loaded(button, "InteractiveSwitchCommonNoElectricComponent", 0);
        press.logic_can_interact = false;
        check(interpret_door()->controls[0].can_activate == TriState::yes,
              "Current interaction range was mistaken for permanent switch lock");
        press.root_completely_uninteractable = true;
        check(interpret_door()->controls[0].can_activate == TriState::no,
              "Explicitly disabled switch admitted");
        press=loaded(button,"InteractiveSwitchCommonNoElectricComponent",0);
        ComponentObservation secondary=press;
        secondary.requested_component=secondary.component_type;secondary.component_found=true;
        secondary.component_sampled_ms=1000;secondary.logic_can_interact=false;secondary.switch_target_state=1;
        press.component_type="Beyond.Gameplay.Core.UnrelatedPrimaryComponent";press.logic_started=false;
        press.components={secondary};press.control_targets=std::vector<std::uint64_t>{door.request.id};
        QueryPlan runtime_controls=dp;runtime_controls.door_controls.clear();
        auto secondary_state=interpret(runtime_controls,{gate,press},1100);
        check(secondary_state->controls.size()==1 && secondary_state->controls[0].can_activate==TriState::yes,
              "A fresh secondary action component was replaced by the unrelated primary core");
        press.components[0].switch_target_state=0;
        check(interpret_door()->controls[0].can_activate==TriState::unknown,
              "Secondary close command was lost while merging entity control targets");
        press.components[0].switch_target_state=1;press.components[0].switch_requires_submission=true;
        check(interpret_door()->controls[0].can_activate==TriState::unknown,
              "Secondary submission requirement was lost while merging entity control targets");
        press.components[0].switch_requires_submission=false;press.components[0].switch_timed=true;
        check(interpret_door()->controls[0].can_activate==TriState::unknown,
              "Secondary timed action was converted to permanent opening");
        press.components[0].switch_timed=false;press.components[0].component_sampled_ms=1;
        gate.sampled_ms=7001;press.sampled_ms=7001;
        check(interpret(dp,{gate,press},7001)->controls[0].can_activate==TriState::unknown,
              "Fresh entity timestamp concealed an expired action component");
        gate=loaded(door,"InteractiveDoorCommonComponent",0);
        press=loaded(button,"InteractiveSwitchCommonNoElectricComponent",0);
        auto scripted_button=button;
        scripted_button.request.script_id=12345;scripted_button.request.slot_id=3;
        scripted_button.request.id=authoring::script_key(12345,3);
        QueryPlan scripted_plan=dp;scripted_plan.requests[1]=scripted_button.request;
        scripted_plan.definitions.erase(button.request.id);
        scripted_plan.definitions.emplace(scripted_button.request.id,scripted_button);
        scripted_plan.door_controls={{scripted_button.request.id,door.request.id}};
        auto scripted_press=loaded(scripted_button,"InteractiveSwitchCommonNoElectricComponent",0);
        scripted_press.resolved_entity_id=777;
        check(interpret(scripted_plan,{gate,scripted_press},1100)->controls[0].can_activate==TriState::yes,
              "A proved script-slot binding was mistaken for a direct entity ID");
        scripted_plan.requests[1].slot_id=4;
        scripted_plan.definitions.at(scripted_button.request.id).request.slot_id=4;
        check(interpret(scripted_plan,{gate,scripted_press},1100)->controls[0].can_activate==TriState::unknown,
              "A different script slot borrowed the resolved operation entity");
        press = loaded(button, "InteractiveSwitchCommonNoElectricComponent", 0);
        press.switch_target_state = 0;
        check(interpret_door()->controls[0].can_activate != TriState::yes,
              "Explicit close command was treated as opening");
        auto reverse_door=door;
        auto reverse_cap=component_capability("Beyond.Gameplay.Core.InteractCommonTwoStateComponent","fixture-reverse-obstacle-binding");
        reverse_cap.runtime="navigation";
        reverse_cap.predicates={{"geometry_state_binding_verified",true},{"model","fixture-reverse-model"},
            {"open_state",0},{"closed_state",1},{"open_view","clear"},{"closed_view","opaque"}};
        reverse_door.request.capabilities={reverse_cap};
        QueryPlan reverse_plan=dp;
        reverse_plan.requests[0]=reverse_door.request;
        reverse_plan.definitions[reverse_door.request.id]=reverse_door;
        auto reverse_observed=loaded(reverse_door,"InteractCommonTwoStateComponent",1);
        reverse_observed.door_model="fixture-reverse-model";
        reverse_observed.door_view_state="opaque";reverse_observed.door_view_settled=true;
        check(interpret(reverse_plan,{reverse_observed,press},1100)->controls[0].can_activate==TriState::yes,
              "Native state-zero opening command was rejected by state-one assumption");
        press.switch_target_state=1;
        check(interpret(reverse_plan,{reverse_observed,press},1100)->controls[0].can_activate==TriState::unknown,
              "State-one command admitted through a state-zero open gate");
        press.switch_target_state.reset();
        reverse_plan.control_conditions[{button.request.id,door.request.id}]={{"target_state",{
            {"type",3},{"values",Json::array({{{"bits",0}}})}}}};
        check(interpret(reverse_plan,{reverse_observed,press},1100)->controls[0].can_activate==TriState::yes,
              "Authored reverse opening command ignored");
        reverse_plan.control_conditions[{button.request.id,door.request.id}]["target_state"]["values"][0]["bits"]=1;
        check(interpret(reverse_plan,{reverse_observed,press},1100)->controls[0].can_activate==TriState::unknown,
              "Authored close command admitted through reverse gate");
        Definition lift{{200,"lift","int_lifter_map02_wulingtech_02"},{}};
        auto l=loaded(lift,"LifterCoreComponent",0); l.lift_max_floor=2; l.available_list={{1,1}};
        check(classify(lift,l,1100).availability==Availability::open,"Floor zero misclassified as closed");
        auto moving=l; moving.logic_can_interact=false; moving.lift_moving=true;
        moving.logic_state=1; moving.entity_property_state=1;
        auto stopped=classify(lift,l,1100), travelling=classify(lift,moving,1100);
        check(travelling.availability==Availability::open && travelling.can_activate==stopped.can_activate,
              "Lift motion or unavailable current-floor interaction must not change connectivity");
        l.available_list={{1,0}};
        auto partial=classify(lift,l,1100);
        check(partial.availability==Availability::open && !stops_open(partial,{0,1}),"Unavailable floor accepted");
        l.lift_max_floor=3; l.available_list={{1,1,0}};
        partial=classify(lift,l,1100);
        check(stops_open(partial,{0,1}) && !stops_open(partial,{0,2}),"Unrelated locked floor disabled usable lift journey");
        l.lift_max_floor=2;
        l.available_list={{1,1}}; l.server_available_list={{0,1}};
        check(classify(lift,l,1100).availability==Availability::unknown,"Conflicting lift floors accepted");
        l.server_available_list.reset(); l.available_list.reset();
        check(classify(lift,l,1100).availability==Availability::unknown,"Missing lift restrictions accepted");
        Definition jump{{300,"jump","int_jump_mushroom"},{}};
        auto j=loaded(jump,"JumpMushroomComponent",1);
        check(classify(jump,j,1100).availability==Availability::open,"Usable jump ignored");
        j.entity_is_locked=true;
        check(classify(jump,j,1100).availability!=Availability::open,"Locked jump accepted");
        Definition rope{{400,"rope","int_rope_port_ver2"},{4,5,6}};
        Definition bottom{{401,"rope","int_rope_port__bottom_ver2"},{4,1,6}};
        rope.request.capabilities={component_capability("Beyond.Gameplay.Core.InteractiveVerticalRopeComponent","fixture-upper-port-action")};
        rope.request.capabilities[0].predicates["self_control"]=true;
        bottom.request.capabilities=rope.request.capabilities;
        bottom.request.capabilities[0].predicates["self_control"]=false;
        QueryPlan plan; plan.scene="test"; plan.generation=4;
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
        // Resident global variables share the identity/binding requirements of
        // map variables. No default, floor value or lock creates a connection.
        Observation global;
        global.id=bridge.request.id; global.sampled_ms=1000;
        global.level_identity_matches=true; global.level_template=bridge.request.template_id;
        global.global_var_binding_verified=true; global.global_var_state=1;
        check(classify(bridge,global,1100).availability==Availability::open,
              "Verified resident global bridge state ignored");
        global.data_valid=false;
        check(classify(bridge,global,1100).availability==Availability::unknown,
              "Explicit invalid entity data bypassed by persistent state");
        global.data_valid.reset();
        global.global_var_state.reset();
        check(classify(bridge,global,1100).availability==Availability::unknown,
              "Missing global key became an open bridge");
        global.global_var_state=1; global.global_var_binding_verified=false;
        check(classify(bridge,global,1100).availability==Availability::unknown,
              "Unbound global variable granted access");
        global.global_var_binding_verified=true; global.map_var_binding_verified=true; global.map_var_state=0;
        check(classify(bridge,global,1100).availability==Availability::unknown,
              "Conflicting map and global state granted access");
        global.map_var_binding_verified=false; global.map_var_state.reset();
        global.global_var_state=0; global.global_var_is_locked=true;
        check(classify(bridge,global,1100).availability==Availability::closed &&
                  classify(bridge,global,1100).can_activate==TriState::no,
              "Locked unexpanded resident bridge granted activation");
        global.global_var_state=1;
        check(classify(bridge,global,1100).availability==Availability::open &&
                  classify(bridge,global,1100).can_activate==TriState::no,
              "Interaction lock erased already expanded persistent bridge");
        global.level_template=rope.request.template_id; global.id=rope.request.id;
        check(classify(rope,global,1100).availability==Availability::open,
              "Verified persistent rope state ignored");
        global.level_identity_matches=false;
        check(classify(rope,global,1100).availability==Availability::unknown,
              "Global state with mismatched resident identity granted access");
        global.level_identity_matches=true; global.sampled_ms=1;
        check(classify(rope,global,7000).availability==Availability::unknown,
              "Expired global state granted access");
        global.sampled_ms=1000; global.id=lift.request.id; global.level_template=lift.request.template_id;
        check(classify(lift,global,1100).availability==Availability::unknown,
              "Resident global lift floor granted unrestricted access");
        // The client variable getter returns Int64. Values which share low
        // 32 bits must not satisfy the same dynamic-surface condition.
        Json wide_predicate={{"kind","map_var"},{"map_id","test-world"},{"key",574},
                             {"compare","eq"},{"value",std::int64_t(0x100000001LL)},{"control_load",true}};
        Json wide_condition={{"kind","all"},{"predicates",Json::array({wide_predicate})}};
        MapVarObservation wide;
        wide.request=*support_request(wide_predicate); wide.sampled_ms=1000;
        wide.synced=true; wide.found=true; wide.value=std::int64_t(0x100000001LL);
        check(support_availability(wide_condition,{wide},1100)==Availability::open,
              "Runtime Int64 map value was truncated");
        wide.value=1;
        check(support_availability(wide_condition,{wide},1100)==Availability::closed,
              "Low 32 bits incorrectly matched full Int64 predicate");
        wide.value=-std::int64_t(0x100000001LL);
        wide_condition["predicates"][0]["value"]=-std::int64_t(0x100000001LL);
        check(support_availability(wide_condition,{wide},1100)==Availability::open,
              "Signed Int64 map value was not preserved");
        std::cout << "mechanism policy tests passed\n";
        return 0;
    } catch(const std::exception &e) { std::cerr<<e.what()<<'\n'; return 1; }
}
