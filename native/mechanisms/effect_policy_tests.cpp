#include "effect_state.hpp"
#include <iostream>
#include <limits>
#include <stdexcept>
using namespace endfield_map;
using namespace endfield_map::mechanisms;
namespace {
void check(bool value, const char *why) { if (!value) throw std::runtime_error(why); }
assets::EffectGeometry effect_fixture() {
    assets::EffectGeometry effect;
    effect.id = 5; effect.source_entity = 42; effect.dynamic_entity = 71;
    effect.effect_binding_verified = effect.transform_verified = effect.geometry_verified =
        effect.geometry_ready_verified = true;
    effect.conditions = {{"kind", "map_var"}, {"scope", "current-map"}, {"compare", "eq"},
                         {"key_name", "fixture-effect"}, {"value", 1}};
    effect.references = {{"source_template_id", "fixture-scroll"},
        {"entry_component","Fixture.OperationComponent"},
        {"operation_activity",{{"component","Fixture.OperationComponent"},{"semantic","exclusive_manual_session"}}}};
    assets::NavigationFace face;
    face.count = 3; face.points[0] = {0, 0, 0}; face.points[1] = {1, 0, 0}; face.points[2] = {0, 0, 1};
    effect.faces.push_back(face);
    return effect;
}
Observation source_fixture() {
    Observation source;
    source.id = source.resolved_entity_id = 42; source.sampled_ms = 1000;
    source.data_valid = source.entity_loaded = true; source.actual_template = "fixture-scroll";
    source.entity_disabled = source.entity_released = source.server_destroyed = false;
    source.root_locked_gameplay = source.root_locked_progress = source.root_original_locked = false;
    source.root_completely_uninteractable = source.info_locked_gameplay = false;
    source.progress_condition_present = false;
    source.logic_initialized = source.logic_started = true;
    source.logic_released = source.logic_hidden = source.logic_paused = false;
    source.manual_operation_active = false;
    source.manual_operation_component="Fixture.OperationComponent";
    source.manual_operation_semantic="exclusive_manual_session";
    source.component_type="Fixture.OperationComponent";
    // The player is far from the operation. This must not forbid planning it.
    source.logic_can_interact = source.logic_interactable = source.logic_pass_show_options = false;
    return source;
}
MapVarObservation variable_fixture(std::int64_t value) {
    MapVarObservation variable;
    variable.request.map_id = "fixture-map"; variable.request.string_key = "fixture-effect";
    variable.sampled_ms = 1000; variable.synced = variable.found = true; variable.value = value;
    return variable;
}
EffectEligibility evaluate(const assets::EffectGeometry &effect, const Observation *source,
                           const std::vector<MapVarObservation> &variables = {}, std::uint64_t now = 2000) {
    return evaluate_effect(effect, source, variables, now, "fixture-map");
}
}
int main() {
    try {
        auto effect = effect_fixture(); auto source = source_fixture();
        {
            auto current=effect;
            current.model_id="arbitrary-state-model";
            current.conditions={{"kind","entity_property"},{"key_name","state"},{"compare","eq"},{"value",7}};
            current.references={{"source_template_id","fixture-scroll"},{"current_state_binding",{
                {"component","Beyond.Gameplay.Core.InteractiveCommonPerformComponent"},
                {"property","state"},{"model_id",current.model_id},{"initial_state_immediate",true}}}};
            current.evidence={{"future_state",{{"projection",{{"shapes",assets::Json::array({{{"state","active-form"}}})}}}}}};
            auto row=source;row.entity_property_state=7;row.server_state=7;
            row.door_model=current.model_id;row.door_view_state="active-form";row.door_view_settled=true;
            auto eligibility=evaluate(current,&row);
            check(eligibility.availability==Availability::open && eligibility.can_plan_manual==TriState::no,
                  "Exact current model form was not selected or invented an interaction");
            row.door_view_settled=false;
            check(evaluate(current,&row).availability==Availability::unknown,"Pending model transition exposed future geometry");
            row.door_view_settled=true;row.door_view_state="other-form";
            check(evaluate(current,&row).availability==Availability::unknown,"A different stable model form was accepted");
            row.door_view_state="active-form";
            row.entity_property_state=row.server_state=0;
            check(evaluate(current,&row).availability==Availability::closed,"Nonmatching form was treated as passable");
            row.entity_property_state=7;
            check(evaluate(current,&row).availability==Availability::unknown,"Pending property update exposed future geometry");
            row.server_state=7;
            check(evaluate(current,&row,{},8000).availability==Availability::unknown,"Stale model state remained passable");
            row.entity_loaded=false;row.data_valid.reset();row.level_identity_matches=true;
            row.component_type.clear();row.core_type.clear();row.logic_state.reset();
            row.level_template="fixture-scroll";row.entity_property_state.reset();row.server_state.reset();
            row.map_var_binding_verified=true;row.map_var_state=7;
            check(evaluate(current,&row).availability==Availability::open,"Resident exact property binding lost streamed-out geometry");
            row.entity_loaded.reset();
            check(evaluate(current,&row).availability==Availability::open,"No runtime entity hid the independent resident state binding");
            row.global_var_binding_verified=true;row.global_var_state=0;
            check(evaluate(current,&row).availability==Availability::unknown,"Conflicting resident state selected a model");
            check(evaluate(current,nullptr).availability==Availability::unknown,"Authored default supplied runtime state");
            assets::Json metadata={{"scene_id","fixture-map"},{"effects",std::vector<assets::EffectGeometry>{current}},
                {"mechanism_graph",{{"nodes",assets::Json::array({{{"id",42},{"template_id","fixture-scroll"},
                    {"position",{0,0,0}},{"capabilities",assets::Json::array()}}})}}}};
            auto queries=query_plan(metadata,1);
            check(queries->inspection_requests.size()==1 && queries->inspection_requests[0].id==42,
                  "Bound current model did not request its source property");
        }
        auto scripted=effect;auto script_source=source;
        const std::uint64_t script_id=654321;const std::uint32_t slot_id=2;
        scripted.source_entity=authoring::script_key(script_id,slot_id);
        scripted.references["source_script_id"]=script_id;scripted.references["source_slot_id"]=slot_id;
        script_source.id=scripted.source_entity;script_source.resolved_entity_id=900001;
        check(evaluate(scripted,&script_source).can_plan_manual==TriState::yes,
              "Exact script-slot identity rejected fresh runtime entity binding");
        scripted.references["source_slot_id"]=std::uint32_t(3);
        check(evaluate(scripted,&script_source).can_plan_manual==TriState::unknown,
              "Different script slot borrowed another operation's entity");
        scripted.references["source_slot_id"]=slot_id;script_source.resolved_entity_id=0;
        check(evaluate(scripted,&script_source).can_plan_manual==TriState::unknown,
              "Unresolved script entity authorized operation");
        script_source.resolved_entity_id=900001;script_source.data_valid.reset();
        check(evaluate(scripted,&script_source).can_plan_manual==TriState::unknown,
              "Unvalidated script resolution authorized operation");
        script_source=source;script_source.resolved_entity_id=900001;
        check(evaluate(effect,&script_source).can_plan_manual==TriState::unknown,
              "Plain entity identity was relaxed for unrelated runtime entity");
        check(evaluate_effect(effect, &source, {}, 2000, {}).can_plan_manual == TriState::unknown,
              "Missing scene context authorized manual planning");
        auto result = evaluate(effect, &source, {variable_fixture(0)});
        check(result.availability == Availability::closed && result.can_plan_manual == TriState::yes,
              "Unfinished puzzle or distant player blocked a proved manual operation");
        check(!effect.completion_verified && effect.reversible, "Fixture must exercise unfinished reversible effects");
        result = evaluate(effect, &source);
        check(result.availability == Availability::unknown && result.can_plan_manual == TriState::yes,
              "Unknown current completion blocked proved future geometry");
        result = evaluate(effect, nullptr, {variable_fixture(1)});
        check(result.availability == Availability::open && result.can_plan_manual == TriState::unknown,
              "Unloaded source erased synchronized completion or invented manual eligibility");
        result = evaluate(effect, &source, {variable_fixture(2)});
        check(result.availability == Availability::closed, "Nonzero value was mistaken for exact completed value");
        auto drawing = source; drawing.manual_operation_active = true;
        result = evaluate(effect, &drawing, {variable_fixture(1)});
        check(result.availability == Availability::unknown && result.can_plan_manual == TriState::yes,
              "Active puzzle UI exposed current geometry or cancelled the independent manual plan");
        drawing.manual_operation_active.reset();
        result = evaluate(effect, &drawing, {variable_fixture(1)});
        check(result.availability == Availability::unknown && result.can_plan_manual == TriState::yes,
              "Unread settling phase became idle or blocked future-form planning");
        auto unbound_activity=source;unbound_activity.manual_operation_component="Unrelated.Component";
        result=evaluate(effect,&unbound_activity,{variable_fixture(1)});
        check(result.availability==Availability::unknown && result.can_plan_manual==TriState::yes,
              "An unrelated idle operation proved current geometry or cancelled manual eligibility");
        unbound_activity=source;unbound_activity.manual_operation_semantic="unknown";
        check(evaluate(effect,&unbound_activity,{variable_fixture(1)}).availability==Availability::unknown,
              "Unproved activity semantics authorized current geometry");
        auto secondary=source;
        ComponentObservation operation_component=static_cast<ComponentObservation&>(source);
        operation_component.requested_component="Fixture.OperationComponent";
        operation_component.component_found=true;operation_component.component_sampled_ms=1000;
        secondary.component_type="UnrelatedPrimaryCore";
        check(evaluate(effect,&secondary).can_plan_manual==TriState::unknown,
              "Unrelated core lifecycle proved a missing operation component");
        secondary.components={operation_component};secondary.logic_started=false;
        check(evaluate(effect,&secondary).can_plan_manual==TriState::yes,
              "Confirmed operation component was replaced by unrelated primary core lifecycle");
        secondary.components[0].logic_started=false;
        check(evaluate(effect,&secondary).can_plan_manual==TriState::unknown,
              "Unstarted entry component authorized its operation");
        secondary.components={operation_component,operation_component};
        check(evaluate(effect,&secondary).can_plan_manual==TriState::unknown,
              "Duplicate operation component samples silently chose one lifecycle");
        QueryPlan shared_plan;shared_plan.scene="fixture-map";shared_plan.effects={effect};
        auto other_source=source;other_source.id=other_source.resolved_entity_id=43;
        other_source.core_type="AnUnrelatedPrimaryCore";other_source.manual_operation_active=true;
        shared_plan.definitions.emplace(43,Definition{{43,"visual",source.actual_template},{}});
        auto shared=with_effect_states(Snapshot{},shared_plan,{source,other_source},{variable_fixture(1)},2000);
        check(shared->devices.front().availability==Availability::unknown &&
              shared->devices.front().can_activate==TriState::yes,
              "Active secondary component exposed shared geometry or cancelled independent manual eligibility");
        other_source.sampled_ms=3000;
        shared=with_effect_states(Snapshot{},shared_plan,{source,other_source},{variable_fixture(1)},2000);
        check(shared->devices.front().availability==Availability::open,"Future observation contaminated current editing state");
        other_source.sampled_ms=1000;other_source.actual_template="different-entry";
        shared=with_effect_states(Snapshot{},shared_plan,{source,other_source},{variable_fixture(1)},2000);
        check(shared->devices.front().availability==Availability::open,"Mismatched shared entry identity contaminated current state");
        drawing.entity_loaded = false;
        result = evaluate(effect, &drawing, {variable_fixture(1)});
        check(result.availability == Availability::open && result.can_plan_manual == TriState::unknown,
              "Unloaded source lost resident completion or acquired manual eligibility");

        auto locked = source; locked.root_locked_progress = true;
        result = evaluate(effect, &locked, {variable_fixture(1)});
        check(result.availability == Availability::open && result.can_plan_manual == TriState::no,
              "Current shape and prerequisite lock were conflated");
        locked = source; locked.progress_condition_present = true; locked.progress_condition_passes = false;
        check(evaluate(effect, &locked).can_plan_manual == TriState::no, "Failed task condition was ignored");
        locked = source; locked.has_electric_power = false;
        check(evaluate(effect, &locked).can_plan_manual == TriState::no, "Missing power was ignored");
        auto unknown = source; unknown.root_locked_progress.reset();
        check(evaluate(effect, &unknown).can_plan_manual == TriState::unknown, "Unread prerequisite became unlocked");
        unknown = source; unknown.progress_condition_present.reset();
        check(evaluate(effect, &unknown).can_plan_manual == TriState::unknown, "Absent task evidence became no task lock");
        unknown = source; unknown.switch_requires_submission = true;
        check(evaluate(effect, &unknown).can_plan_manual == TriState::unknown, "Unverified item submission was allowed");
        unknown = source; unknown.switch_timed = true;
        check(evaluate(effect, &unknown).can_plan_manual == TriState::unknown, "Timed lifetime was treated as persistent");

        for (auto invalidate : {0, 1, 2, 3}) {
            auto bad = source;
            if (invalidate == 0) bad.id = 99;
            if (invalidate == 1) bad.resolved_entity_id = 99;
            if (invalidate == 2) bad.actual_template = "another-template";
            if (invalidate == 3) bad.sampled_ms = 3000;
            result = evaluate(effect, &bad, {variable_fixture(1)});
            check(result.availability == Availability::unknown && result.can_plan_manual == TriState::unknown,
                  "Untrusted loaded source supplied idle-phase proof or authorized operation");
        }
        result = evaluate(effect, &source, {variable_fixture(1)}, 8000);
        check(result.availability == Availability::unknown && result.can_plan_manual == TriState::unknown,
              "Expired evidence was reused");

        auto wrong_map = variable_fixture(1); wrong_map.request.map_id = "other-map";
        result = evaluate(effect, &source, {wrong_map});
        check(result.availability == Availability::unknown && result.can_plan_manual == TriState::yes,
              "Cross-map completion leaked or absent completion blocked manual planning");
        auto unsynced = variable_fixture(1); unsynced.synced = false;
        check(evaluate(effect, &source, {unsynced}).availability == Availability::unknown, "Unsynchronized completion accepted");
        check(evaluate(effect, &source, {variable_fixture(1), variable_fixture(0)}).availability == Availability::unknown,
              "Contradictory same-sample values silently chose a result");
        auto newer = variable_fixture(0); newer.sampled_ms = 1500;
        check(evaluate(effect, &source, {variable_fixture(1), newer}).availability == Availability::closed,
              "Older completion survived a newer clear operation");
        newer.found = false;
        check(evaluate(effect, &source, {variable_fixture(1), newer}).availability == Availability::unknown,
              "New unavailable observation resurrected an older completion");
        auto int_key = variable_fixture(1); int_key.request.string_key.clear(); int_key.request.int_key = 81;
        int_key.resolved_string_key = "fixture-effect";
        check(evaluate(effect, &source, {int_key}).availability == Availability::open, "Resolved integer key was discarded");
        int_key.resolved_string_key = "another-key";
        check(evaluate(effect, &source, {int_key}).availability == Availability::unknown, "Unrelated integer key supplied completion");

        for (auto invalidate : {0, 1, 2, 3, 4, 5, 6}) {
            auto bad = effect;
            if (invalidate == 0) bad.effect_binding_verified = false;
            if (invalidate == 1) bad.transform_verified = false;
            if (invalidate == 2) bad.geometry_verified = false;
            if (invalidate == 3) bad.geometry_ready_verified = false;
            if (invalidate == 4) bad.faces.clear();
            if (invalidate == 5) bad.position.x = std::numeric_limits<float>::quiet_NaN();
            if (invalidate == 6) bad.conditions["compare"] = "unsupported";
            result = evaluate(bad, &source, {variable_fixture(1)});
            check(result.availability == Availability::unknown && result.can_plan_manual == TriState::unknown,
                  "Missing action/shape/predicate proof was promoted");
        }
        auto overflow = effect; overflow.conditions["value"] = (std::numeric_limits<std::uint64_t>::max)();
        check(evaluate(overflow, &source).can_plan_manual == TriState::unknown, "Predicate integer overflow accepted");
        std::cout << "effect policy: independent completion/prerequisites, manual puzzles, scene identity, freshness, and geometry proof passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
