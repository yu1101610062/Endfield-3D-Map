#include "policy.hpp"
#include <iostream>
#include <stdexcept>
using namespace endfield_map::mechanisms;
namespace {
void check(bool ok,const char *message) {if(!ok)throw std::runtime_error(message);}
Capability cap(const char *component) {return component_capability(component,"fixture-actual-component-definition");}
Observation sample(const Definition &d,const Capability &c,int state) {
    Observation o;o.id=d.request.id;o.sampled_ms=1000;o.actual_template=d.request.template_id;o.data_valid=true;
    o.entity_loaded=true;o.entity_disabled=o.entity_released=o.server_destroyed=false;
    o.root_locked_gameplay=o.root_locked_progress=o.root_original_locked=o.root_completely_uninteractable=false;
    o.info_locked_gameplay=false;o.progress_condition_present=false;
    o.component_type=c.component;o.logic_state=o.entity_property_state=state;
    o.logic_initialized=o.logic_started=true;o.logic_released=o.logic_hidden=o.logic_paused=false;
    o.logic_enabled=true;o.logic_can_interact=false;return o;
}
}
int main() {
    try {
        const auto motion=cap("Beyond.Gameplay.Core.AutoMovePlatformComponent");
        Definition d{{42,"entirely-new-ui-style","unseen-template-on-unseen-map"},{}};
        d.request.capabilities={motion};auto o=sample(d,motion,1);
        check(classify(d,o,1100).availability==Availability::open,"Template/UI name still controls component semantics");
        o.logic_state=o.entity_property_state=0;
        check(classify(d,o,1100).availability==Availability::closed,"Paused motion lost its own state semantics");
        const auto lift=cap("Beyond.Gameplay.Core.LifterCoreComponent");
        d.request.capabilities={lift};o=sample(d,lift,0);o.lift_max_floor=2;o.available_list={{1,1}};
        check(classify(d,o,1100).availability==Availability::open,"Floor zero reused motion OFF semantics");
        const auto lift_button=cap("Beyond.Gameplay.Core.InteractiveLifterButtonComponent");
        check(lift_button.semantic=="lift_call_access" && lift_button.runtime=="inspection" &&
              lift_button.predicates.at("missing_floor")==0 &&
              lift_button.predicates.at("property_scope")=="component" && needs_runtime(lift_button) &&
              !has_semantic(std::vector<Capability>{lift_button},"target_state_action"),
              "A typed lift call was lost or promoted to a permanent state assignment");
        check(interaction_entry_components(std::vector<Capability>{lift_button})==
              std::vector<std::string>{lift_button.component},"Lift access omitted its actual operation component");
        d.request.capabilities={lift,lift_button};
        check(classify(d,o,1100).availability==Availability::open,
              "An inspection-only call button blocked an independently usable lift");
        auto wrong_button=lift_button;wrong_button.semantic="target_state_action";
        check(!usable_declaration(wrong_button),"Lift call identity accepted switch-state semantics");

        d.request.capabilities={motion,lift};o=sample(d,motion,1);
        ComponentObservation moving=static_cast<ComponentObservation&>(o);
        moving.requested_component=motion.component;moving.component_found=true;moving.component_sampled_ms=1000;
        auto lift_obs=sample(d,lift,1);lift_obs.lift_max_floor=2;lift_obs.available_list={{1,1}};
        ComponentObservation lifting=static_cast<ComponentObservation&>(lift_obs);
        lifting.requested_component=lift.component;lifting.component_found=true;lifting.component_sampled_ms=1000;
        o.available_list={{1,1}};o.components={moving,lifting};
        auto restored=component_json(lifting).get<ComponentObservation>();
        check(restored.requested_component==lifting.requested_component && restored.logic_state==lifting.logic_state &&
              restored.lift_max_floor==lifting.lift_max_floor && restored.component_sampled_ms==1000,
              "Component observation replay lost native semantics or freshness");
        auto replay_source=o;
        replay_source.manual_operation_component="Future.OperationComponent";
        replay_source.manual_operation_semantic="exclusive_manual_session";
        replay_source.manual_operation_active=false;replay_source.control_targets=std::vector<std::uint64_t>{};
        replay_source.level_identity_matches=true;replay_source.level_template=d.request.template_id;
        MapVarObservation mapvar;mapvar.request={"actual-map",53,"key","state"};
        mapvar.sampled_ms=1000;mapvar.synced=mapvar.found=true;mapvar.value=std::int64_t(0x100000001LL);
        mapvar.resolved_map_id="actual-map";mapvar.map_scope_source="verified-containing-map";
        replay_source.map_vars={mapvar};replay_source.map_var_binding_verified=true;
        replay_source.global_vars={{7,true,std::int64_t(-0x100000001LL),"key","state",""}};
        replay_source.interaction.entity_id=d.request.id;replay_source.interaction.sampled_ms=1000;
        replay_source.interaction.nav_origin_verified=true;replay_source.interaction.player_body_offset={{0,.4f,0}};
        InteractionSiteCandidate candidate;candidate.identity="actual-trigger";candidate.sampled_ms=1000;
        candidate.requested_operation_component="Future.OperationComponent";
        candidate.operation_component_type=candidate.requested_operation_component;candidate.operation_component_uid=234;
        candidate.action_method="OpenUI";candidate.action_bound_to_core=true;candidate.trigger_id=1;
        candidate.world_bounds_min={{1,2,3}};candidate.world_bounds_max={{4,5,6}};
        candidate.world_polygons={{{1,2,3},{4,2,3},{4,2,6}}};candidate.condition_succeeded=true;
        candidate.raw_leader_in_trigger_now=false;replay_source.interaction.candidates={candidate};
        auto complete=observation_json(replay_source);
        auto replay=complete.get<Observation>();
        check(observation_json(replay)==complete && classify(d,replay,1100).availability==Availability::open,
              "Complete observation replay changed a component, interaction, variable, or policy result");
        complete.erase("data_valid");
        check(classify(d,complete.get<Observation>(),1100).availability==Availability::unknown,
              "Missing replay identity evidence became valid by default");
        check(classify(d,o,1100).availability==Availability::open,"Independent capability observations were not composed");
        o.components.pop_back();
        check(classify(d,o,1100).availability==Availability::unknown,"Missing second component was replaced by the first");
        o.components={moving,lifting};o.components[1].component_sampled_ms=1;
        check(classify(d,o,7000).availability==Availability::unknown,"Expired component sample authorized traversal");
        o.sampled_ms=1000;o.components[1].component_sampled_ms=1000;o.components.push_back(lifting);
        check(classify(d,o,1100).availability==Availability::unknown,"Duplicate component samples silently won");
        auto wrong=motion;wrong.semantic="binary_presence";
        d.request.capabilities={wrong};o=sample(d,motion,1);
        check(classify(d,o,1100).availability==Availability::unknown,"Descriptor reassigned a component's native meaning");

        const auto prop=component_capability("Beyond.Gameplay.Core.UnknownNewComponent","actual-registry");
        check(!needs_runtime(prop),"Unknown ordinary props entered the runtime poller");
        auto two_state=cap("Beyond.Gameplay.Core.InteractCommonTwoStateComponent");
        check(!needs_runtime(two_state),"Generic two-state components were all assumed to be doors");
        nlohmann::json graph={{"scene_id","new-map"}};
        auto &mechanisms=graph["mechanism_graph"];
        mechanisms={{"schema",1},{"nodes",nlohmann::json::array()},{"relations",nlohmann::json::array()}};
        mechanisms["nodes"].push_back({{"id",std::uint64_t(42)},{"template_id","new-template"},{"kind","visual"},
            {"position",{1,2,3}},{"capabilities",std::vector<Capability>{motion}}});
        mechanisms["nodes"].push_back({{"id",std::uint64_t(43)},{"template_id","plain-prop"},{"position",{4,5,6}},
            {"capabilities",std::vector<Capability>{prop,two_state}}});
        const auto queries=query_plan(graph,3);
        check(queries->requests.size()==1 && queries->requests[0].id==42,
              "Registry scope either dropped a new style or polled ordinary props");
        auto operation=motion;operation.behavior="geometry_effect";operation.semantic="model_facts_assignment";
        operation.component="Future.OperationComponent";operation.runtime="inspection";
        operation.effects={{{"dynamic_entity",71},{"future_facts",{{"typed-value",2}}}}};
        operation.evidence={{"entry_method","OpenUI"},{"manual_action","solve"},
            {"operation_activity",{{"component",operation.component},{"semantic","exclusive_manual_session"}}}};
        auto roundtrip=nlohmann::json(operation).get<Capability>();
        check(roundtrip.effects==operation.effects && roundtrip.evidence==operation.evidence && needs_runtime(roundtrip),
              "A generic proved operation lost its assignments or activity binding in serialization");
        auto second_operation=operation;second_operation.component="Another.OperationComponent";
        auto ignored=operation;ignored.component="Unproved.OperationComponent";ignored.verified=false;
        const auto entries=interaction_entry_components(std::vector<Capability>{motion,operation,second_operation,operation,ignored});
        check(entries==std::vector<std::string>{"Another.OperationComponent","Future.OperationComponent"},
              "Operation discovery kept only the primary core, invented an unproved owner, or duplicated an action owner");
        operation.verified=false;
        check(!needs_runtime(operation),"Unverified operation capability was scheduled as proved");
        std::cout<<"mechanism capability tests passed\n";
        return 0;
    } catch(const std::exception &e) {std::cerr<<e.what()<<'\n';return 1;}
}
