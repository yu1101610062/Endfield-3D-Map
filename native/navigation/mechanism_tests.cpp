#include "planner.hpp"
#include "follow.hpp"
#include "worker.hpp"
#include "route_state.hpp"
#include "mechanisms/policy.hpp"
#include "assets/collision.hpp"
#include "assets/supports.hpp"
#include "navigation/effects.hpp"
#include <cstring>
#include <iostream>
#include <thread>
using namespace endfield_map;
using namespace endfield_map::navigation;
namespace {
void check(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}
assets::NavigationFace rectangle(float x0, float x1, float y, float z0 = 0, float z1 = 4) {
    assets::NavigationFace face;
    face.count = 4;
    face.points = {Point{x0,y,z0}, Point{x1,y,z0}, Point{x1,y,z1}, Point{x0,y,z1}};
    return face;
}
Scene base() {
    Scene scene;
    scene.id = "mechanism-test";
    scene.generation = 7;
    scene.revision = 1;
    return scene;
}
void bridge(Scene &scene, std::uint64_t id, float from, float to, float height = 0) {
    assets::Connection link{"bridge", id, 0, {{from,height,2},{to,height,2}}};
    link.deck.push_back(rectangle(from,to,height,1,3));
    scene.connections.push_back(std::move(link));
}
Scene two_shores() {
    auto scene = base();
    scene.faces = {rectangle(0,4,0), rectangle(40,44,0)};
    bridge(scene,100,4,40);
    return scene;
}
TrackingTarget target(float x, float y = 0, float z = 2) {
    TrackingTarget result;
    result.status = TrackingStatus::tracked;
    result.x = x; result.y = y; result.z = z;
    std::strcpy(result.scene,"mechanism-test");
    std::strcpy(result.key,"goal");
    return result;
}
std::shared_ptr<mechanisms::Snapshot> snapshot() {
    auto result = std::make_shared<mechanisms::Snapshot>();
    result->scene = "mechanism-test";
    result->generation = 7;
    result->revision = 1;
    result->received_ms = 100;
    return result;
}
void device(mechanisms::Snapshot &state, std::uint64_t id, mechanisms::Availability available,
            bool permanent = true) {
    state.devices.push_back({id,available,mechanisms::TriState::unknown,permanent});
}
void control(mechanisms::Snapshot &state, std::uint64_t id, std::uint64_t target, Point position) {
    state.controls.push_back({id,target,{position.x,position.y,position.z},mechanisms::TriState::yes,true});
}
bool has_action(const Route &route, Action action) {
    return std::any_of(route.segments.begin(),route.segments.end(),
                       [&](auto &segment){return segment.action==action;});
}
void door_tests() {
    auto scene = base();
    scene.faces = {rectangle(0, 20, 0)};
    assets::Connection door{"door", 900, 0, {{10, 0, 2}, {10, 0, 2}}};
    door.blockers.push_back({{10, 10, 2}, {Point{.4f, 0, 0}, Point{0, 10, 0}, Point{0, 0, 4}}});
    scene.connections.push_back(door);
    // Include real detail triangles: subdivision must not project back onto the unsplit face.
    scene.triangles = {{0, 0, 0}, {20, 0, 0}, {20, 0, 4}, {0, 0, 0}, {20, 0, 4}, {0, 0, 4}};
    scene.owners = {0, 0};
    Planner planner(scene, {}, Options{true, false});
    auto state = snapshot();
    device(*state, 900, mechanisms::Availability::closed);
    planner.set_mechanisms(state);
    auto closed = planner.route({2, 0, 2}, target(18));
    check(closed.status != Status::ready, "Closed door crossed inside a single original nav polygon");
    check(planner.route({2, 0, 2}, target(4)).status == Status::ready,
          "Door blocked same-side local walking");
    state = snapshot();
    device(*state, 900, mechanisms::Availability::open);
    planner.set_mechanisms(state);
    auto opened = planner.route({2, 0, 2}, target(18));
    check(opened.status == Status::ready, "Open door did not reconnect subdivided polygon");
    check(
        std::any_of(opened.segments.begin(), opened.segments.end(),
                    [](auto &s) { return std::find(s.gates.begin(), s.gates.end(), 900) != s.gates.end(); }),
        "Door dependency missing from published corridor");
    auto shut = std::make_shared<mechanisms::Snapshot>(*state);
    shut->devices[0].availability = mechanisms::Availability::closed;
    check(refresh_route_state(opened, shut.get(), scene.id, scene.generation).availability ==
              RouteAvailability::blocked,
          "Closing door did not invalidate remaining walking route");
    auto passed = follow_route(opened, {17, 0, 2});
    check(passed && refresh_route_state(*passed, shut.get(), scene.id, scene.generation).availability ==
                        RouteAvailability::valid,
          "Door already behind the player invalidated the remaining route");
    shut->devices.clear();
    planner.set_mechanisms(shut);
    check(planner.route({2, 0, 2}, target(18)).status == Status::conditions_unconfirmed,
          "Unknown door was assumed passable");
    state = snapshot();
    device(*state, 900, mechanisms::Availability::closed);
    control(*state, 901, 900, {3, 0, 2});
    planner.set_mechanisms(state);
    auto activated = planner.route({2, 0, 2}, target(18));
    check(activated.status == Status::ready && has_action(activated, Action::activate),
          "Reachable verified door control not routed before crossing");
    check(refresh_route_state(activated, state.get(), scene.id, scene.generation).availability ==
              RouteAvailability::valid,
          "Planned door control lost its effect during refresh");
    state->controls[0].position = {18, 0, 2};
    planner.set_mechanisms(state);
    check(planner.route({2, 0, 2}, target(18)).status != Status::ready,
          "Control on inaccessible side opened door remotely");
    // Exercise the actual interpreter -> search path, not a hand-made Control.
    assets::Json metadata = {{"scene_id", scene.id}, {"mechanisms", {
        {{"entity_id", "900"}, {"kind", "door"}, {"template_id", "int_door_common02"}, {"position", {10,0,2}}},
        {{"entity_id", "901"}, {"kind", "switch"}, {"template_id", "int_switch_wuling"}, {"position", {3,0,2}}}}},
        {"mechanism_graph", {{"schema", 2}, {"relations", {
            {{"source", 901}, {"target", 900}, {"relation", "control"}, {"resolved", true}}
        }}}}};
    metadata["mechanisms"][0]["capabilities"]=std::vector{mechanisms::component_capability(
        "Beyond.Gameplay.Core.InteractiveDoorCommonComponent","fixture-native-component")};
    metadata["mechanisms"][1]["capabilities"]=std::vector{mechanisms::component_capability(
        "Beyond.Gameplay.Core.CommonSwitchComponent","fixture-native-component")};
    metadata["mechanism_graph"]["nodes"]=metadata["mechanisms"];
    auto plan = *mechanisms::query_plan(metadata, scene.generation);
    mechanisms::Observation gate;
    gate.id = 900;
    gate.sampled_ms = 1000;
    gate.actual_template = "int_door_common02";
    gate.component_type = "Beyond.Gameplay.Core.InteractiveDoorCommonComponent";
    gate.door_model = "int_door_v3_common02_postmodel";
    gate.data_valid = gate.entity_loaded = gate.logic_initialized = gate.logic_started = true;
    gate.logic_released = gate.logic_hidden = gate.logic_paused = false;
    gate.logic_state = gate.entity_property_state = 0;
    auto unlocked=[](mechanisms::Observation &o) {
        o.resolved_entity_id=o.id;
        o.entity_loaded=o.logic_initialized=o.logic_started=true;
        o.entity_disabled=o.entity_released=o.logic_released=o.logic_hidden=o.logic_paused=false;
        o.root_locked_gameplay=o.root_locked_progress=o.info_locked_gameplay=false;
        o.root_original_locked=o.root_completely_uninteractable=o.progress_condition_present=false;
    };
    unlocked(gate);
    mechanisms::Observation button;
    button.id=901;button.sampled_ms=1000;button.data_valid=true;
    button.actual_template="int_switch_wuling";
    button.component_type="Beyond.Gameplay.Core.CommonSwitchComponent";
    unlocked(button);
    button.switch_target_state=1;
    button.switch_requires_submission=button.switch_timed=false;
    button.logic_can_interact=false; // Distance is checked by the route, not by a remote CanInteract sample.
    auto interpreted = mechanisms::interpret(plan, {gate,button}, 1100);
    planner.set_mechanisms(interpreted);
    auto conditional = planner.route({2, 0, 2}, target(18));
    check(conditional.status == Status::ready && has_action(conditional, Action::activate),
          "Authored reachable switch did not produce a complete conditional door route");
    check(refresh_route_state(conditional, interpreted.get(), scene.id, scene.generation).availability ==
              RouteAvailability::valid,
          "Inferred door action was lost during route refresh");
    // Template defaults omitted from static LevelData can arrive through the
    // client's effective blackboard. They must enter the same conditional search.
    auto dynamic_plan = plan;
    dynamic_plan.door_controls.clear();
    button.control_targets = {{900}};
    planner.set_mechanisms(mechanisms::interpret(dynamic_plan, {gate, button}, 1100));
    check(planner.route({2,0,2}, target(18)).status == Status::ready,
          "Effective runtime control did not reach the planner");
    button.control_targets = std::vector<std::uint64_t>{};
    planner.set_mechanisms(mechanisms::interpret(plan, {gate, button}, 1100));
    check(planner.route({2,0,2}, target(18)).status != Status::ready,
          "An observed empty target list resurrected an authored door control");
    button.control_targets = {{900}};
    button.control_targets_conflict = true;
    planner.set_mechanisms(mechanisms::interpret(plan, {gate, button}, 1100));
    check(planner.route({2,0,2}, target(18)).status != Status::ready,
          "Conflicting runtime target lists opened a door");
    plan.definitions.at(901).position = {18, 0, 2};
    button.control_targets_conflict=false;
    planner.set_mechanisms(mechanisms::interpret(plan, {gate,button}, 1100));
    check(planner.route({2, 0, 2}, target(18)).status != Status::ready,
          "Authored control behind its own closed door was remotely activated");
    plan.definitions.at(901).position = {3, 0, 2};
    gate.root_locked_progress = true;
    planner.set_mechanisms(mechanisms::interpret(plan, {gate,button}, 1100));
    check(planner.route({2, 0, 2}, target(18)).status != Status::ready,
          "Conditional door route bypassed an explicit progress lock");
    // A finite door must not seal the whole nav face; allow a real side passage.
    auto wide = base();
    wide.faces = {rectangle(0, 20, 0, -8, 8)};
    door.blockers[0].axes[2] = {0, 0, 1};
    wide.connections = {door};
    Planner bypass(wide, {}, Options{true, false});
    state->controls.clear();
    bypass.set_mechanisms(state);
    auto detour = bypass.route({2, 0, 0}, target(18, 0, 0));
    check(detour.status == Status::ready, "Finite closed door blocked a valid side passage");
    for (auto &s : detour.segments)
        check(s.gates.empty(), "Door detour still crosses closed collider");
    auto low = base();
    low.faces = {rectangle(0, 20, 0)};
    door.blockers[0] = {{10, .2f, 2}, {Point{.15f, 0, 0}, Point{0, .2f, 0}, Point{0, 0, 4}}};
    low.connections = {door};
    Planner over(low, {}, Options{true, false});
    over.set_mechanisms(state);
    auto jumping = over.route({2, 0, 2}, target(18));
    check(jumping.status == Status::ready && has_action(jumping, Action::jump),
          "Low closed obstacle blocked a collision-checked jump over it");
    // The same horizontal position on a different floor is not a door crossing.
    auto above = base();
    above.faces = {rectangle(0, 20, 30)};
    above.connections = {door};
    Planner floor(above, {}, Options{true, false});
    floor.set_mechanisms(state);
    check(floor.route({2, 30, 2}, target(18, 30)).status == Status::ready,
          "Door blocked unrelated upper floor");
    auto runway = base();
    runway.faces = {rectangle(0, 4, 0), rectangle(8, 12, 0)};
    door.blockers[0] = {{1.8f, 10, 2}, {Point{.1f, 0, 0}, Point{0, 10, 0}, Point{0, 0, 4}}};
    runway.connections = {door};
    auto surfaces = std::make_shared<traversal::Surfaces>(
        traversal::Surfaces{{}, 100, 100, {}, auto_camera::Terrain({})});
    // Both gaits need two metres of continuous run-up behind the launch.
    surfaces->motion.run_accel = surfaces->motion.run_speed * surfaces->motion.run_speed / 4;
    surfaces->motion.sprint_accel = surfaces->motion.sprint_speed * surfaces->motion.sprint_speed / 4;
    runway.surfaces = surfaces;
    Planner run(runway, {}, Options{true, false});
    state = snapshot();
    device(*state, 900, mechanisms::Availability::open);
    run.set_mechanisms(state);
    auto flight = run.route({3, 0, 2}, target(10));
    check(flight.status == Status::ready && has_action(flight, Action::jump),
          "Open door incorrectly broke continuous run-up ground");
    check(std::any_of(flight.segments.begin(), flight.segments.end(),
                      [](const auto &s) {
                          return s.action == Action::jump &&
                                 std::find(s.gates.begin(), s.gates.end(), 900) != s.gates.end();
                      }),
          "Jump omitted the door crossed by its run-up");
    state = snapshot();
    device(*state, 900, mechanisms::Availability::closed);
    run.set_mechanisms(state);
    check(run.route({3, 0, 2}, target(10)).status != Status::ready,
          "Closed rear door supplied an impossible run-up");
}
void lift_floor_tests() {
    auto scene=base();
    scene.faces={rectangle(0,4,0),rectangle(0,4,20),rectangle(0,4,40)};
    assets::Connection lift{"lift",800,0,{{2,0,2},{2,20,2},{2,40,2}}};
    lift.buttons={{801,{2,0,2},0,false},{802,{2,20,2},1,false},{803,{2,40,2},2,false}};
    scene.connections.push_back(lift);
    Planner planner(scene,{},Options{true,false});
    auto states=snapshot();device(*states,800,mechanisms::Availability::open,false);
    for (std::uint64_t id : {801,802,803}) device(*states,id,mechanisms::Availability::open,false);
    states->devices[0].available_stops={1,1,0};planner.set_mechanisms(states);
    auto route=planner.route({2,0,2},target(2,20));
    check(route.status==Status::ready && has_action(route,Action::lift),"Locked third floor blocked usable first-to-second floor journey");
    const auto segment=std::find_if(route.segments.begin(),route.segments.end(),[](auto &s){return s.action==Action::lift;});
    check(segment->stops==std::array{0,1},"Lift route lost authored stop indices");
    check(refresh_route_state(route,states.get(),scene.id,scene.generation).availability==RouteAvailability::valid,"Usable partial lift route invalidated");
    auto closed=std::make_shared<mechanisms::Snapshot>(*states);closed->devices[0].available_stops={1,0,1};
    check(refresh_route_state(route,closed.get(),scene.id,scene.generation).availability==RouteAvailability::blocked,"Closed destination floor did not invalidate remaining lift segment");
    check(planner.route({2,0,2},target(2,40)).status!=Status::ready,"Planner used locked third floor");
    closed->devices[0].available_stops={1,1,1};planner.set_mechanisms(closed);
    check(planner.route({2,0,2},target(2,40)).status==Status::ready,"Unlocked floor remained unreachable");
    scene.connections[0].buttons[0].inferred=true;
    Planner unproved(scene,{},Options{true,false});
    unproved.set_mechanisms(closed);
    check(unproved.route({2,0,2},target(2,20)).status!=Status::ready,
          "Legacy height-inferred button created an unproved elevator boarding link");
    check(unproved.route({2,20,2},target(2,40)).status==Status::ready,
          "An unproved first-floor button blocked independent explicit stop bindings");
    scene.connections[0].buttons[0].inferred=false;
    scene.connections[0].buttons.push_back({804,{2,0,2},0,false});
    Planner alternatives(scene,{},Options{true,false});
    auto access=std::make_shared<mechanisms::Snapshot>(*closed);
    access->devices[1].availability=mechanisms::Availability::closed;
    device(*access,804,mechanisms::Availability::open,false);
    alternatives.set_mechanisms(access);
    auto via_alternative=alternatives.route({2,0,2},target(2,20));
    check(via_alternative.status==Status::ready && std::any_of(via_alternative.segments.begin(),via_alternative.segments.end(),
          [](auto &s){return s.action==Action::lift && std::find(s.gates.begin(),s.gates.end(),804)!=s.gates.end();}),
          "Locked call button erased a separately unlocked boarding alternative");
    access->devices.back().availability=mechanisms::Availability::closed;
    alternatives.set_mechanisms(access);
    check(alternatives.route({2,0,2},target(2,20)).status!=Status::ready,
          "Unlocked elevator floor mask bypassed every call button's own lock");
    check(refresh_route_state(via_alternative,access.get(),scene.id,scene.generation).availability==RouteAvailability::blocked,
          "Call button lock change did not invalidate its remaining boarding dependency");
    access->devices[1].availability=mechanisms::Availability::open;
    access->devices[2].availability=mechanisms::Availability::closed;
    alternatives.set_mechanisms(access);
    check(alternatives.route({2,0,2},target(2,20)).status==Status::ready,
          "A locked destination call button incorrectly prevented leaving the elevator");
}
void state_tests() {
    auto scene = two_shores();
    Planner planner(scene, {}, Options{true,false});
    auto state = snapshot();
    device(*state,100,mechanisms::Availability::open);
    planner.set_mechanisms(state);
    auto route = planner.route({2,0,2},target(42));
    check(route.status==Status::ready && has_action(route,Action::bridge) && !has_action(route,Action::activate),
          "observed open bridge is usable without a fabricated switch visit");
    state = snapshot();
    device(*state,100,mechanisms::Availability::closed);
    control(*state,101,100,{2,0,2});
    planner.set_mechanisms(state);
    route = planner.route({1,0,2},target(42));
    check(route.status==Status::ready && has_action(route,Action::activate),
          "closed bridge is reachable by visiting its near-side switch first");
    auto interaction = std::find_if(route.segments.begin(),route.segments.end(),
                                    [](auto &s){return s.action==Action::activate;});
    check(interaction->control==101 && interaction->device==100 && interaction->a.x==interaction->b.x,
          "zero-length activation preserves both the real control and target identities");
    check(std::none_of(route.segments.begin(),interaction,[](auto &s){return s.action==Action::bridge;}),
          "cannot cross the bridge before activating it");
    // A fresh query must not inherit the previous route's hypothetical opening.
    state = snapshot();
    device(*state,100,mechanisms::Availability::closed);
    control(*state,101,100,{42,0,2});
    planner.set_mechanisms(state);
    route = planner.route({2,0,2},target(42));
    check(route.status==Status::no_route && route.segments.empty(),
          "far-side control cannot justify crossing its own closed bridge");
    route = planner.route({41,0,2},target(42));
    check(route.status==Status::ready || route.status==Status::arrived,
          "same goal from the other shore uses its actual new start");
    planner.set_mechanisms(snapshot());
    route = planner.route({2,0,2},target(42));
    check(route.status==Status::conditions_unconfirmed && route.segments.empty(),
          "missing production state is unknown, never an open device");
    state = snapshot();
    device(*state,100,mechanisms::Availability::closed,false);
    control(*state,101,100,{2,0,2});
    planner.set_mechanisms(state);
    route = planner.route({2,0,2},target(42));
    check(route.status!=Status::ready && route.segments.empty(),
          "timed or nonmonotonic device cannot use the permanent unlock model");
    route = planner.route({20,0,2},target(42));
    check(route.status==Status::conditions_unconfirmed,
          "closed bridge geometry cannot become the player's current support");
    planner.set_mechanisms({});
    route = planner.route({2,0,2},target(42));
    check(route.status==Status::ready && route.needs_check,
          "explicit null preserves geometry-only diagnostic behavior");
}
void chain_tests() {
    auto scene = base();
    scene.faces = {rectangle(0,4,0),rectangle(40,44,0),rectangle(80,84,0)};
    bridge(scene,100,4,40);
    bridge(scene,200,44,80);
    auto state = snapshot();
    device(*state,100,mechanisms::Availability::closed);
    device(*state,200,mechanisms::Availability::closed);
    control(*state,101,100,{2,0,2});
    control(*state,201,200,{42,0,2});
    Planner planner(scene,{},Options{true,false});
    planner.set_mechanisms(state);
    auto route=planner.route({1,0,2},target(82));
    std::vector<std::uint64_t> actions;
    for(const auto &segment:route.segments)
        if(segment.action==Action::activate) actions.push_back(segment.device);
    check(route.status==Status::ready && actions==std::vector<std::uint64_t>{100,200},
          "chain unlocks preserve each physical switch visit in order");
    state=snapshot();
    device(*state,100,mechanisms::Availability::closed);
    device(*state,200,mechanisms::Availability::closed);
    control(*state,101,100,{82,0,2});
    control(*state,201,200,{42,0,2});
    planner.set_mechanisms(state);
    route=planner.route({2,0,2},target(82));
    check(route.status==Status::no_route && route.segments.empty(),
          "mutually inaccessible controls do not self-activate a cycle");
}
void directed_trap_test() {
    auto scene=two_shores();
    // The switch is reachable by dropping, but there is no way back to the
    // bridge's high entrance. A global reachable-switch closure would lie.
    scene.faces.push_back(rectangle(0,4,-20,5,9));
    auto state=snapshot();
    device(*state,100,mechanisms::Availability::closed);
    control(*state,101,100,{2,-20,7});
    Planner planner(scene,{},Options{true,false});
    planner.set_mechanisms(state);
    auto to_control=planner.route({2,0,2},target(2,-20,7));
    check(to_control.status==Status::ready && has_action(to_control,Action::drop),
          "the one-way control location really is reachable");
    auto route=planner.route({2,0,2},target(42));
    check(route.status==Status::no_route && route.segments.empty(),
          "reaching a switch must not teleport the player back from a one-way trap");
}
void dependency_and_alternative_tests() {
    auto scene = base();
    scene.faces = {rectangle(0,4,0),rectangle(40,44,0)};
    bridge(scene,100,4,20);
    bridge(scene,200,20.5f,40);
    auto state=snapshot();
    device(*state,100,mechanisms::Availability::open);
    device(*state,200,mechanisms::Availability::closed);
    Planner planner(scene,{},Options{true,false});
    planner.set_mechanisms(state);
    auto route=planner.route({2,0,2},target(42));
    check(route.status==Status::no_route,
          "jumping between two decks requires the destination bridge to be open too");
    state=std::make_shared<mechanisms::Snapshot>(*state);
    state->devices[1].availability=mechanisms::Availability::open;
    state->revision++;
    planner.set_mechanisms(state);
    route=planner.route({2,0,2},target(42));
    check(route.status==Status::ready && has_action(route,Action::jump),
          "the same two-deck jump is valid when both devices are open");

    auto alternate=base();
    alternate.faces={rectangle(0,4,0),rectangle(0,4,40)};
    // Two independently controlled elevators share the same endpoint faces.
    // The first, closed one must not erase its open parallel alternative.
    for(std::uint64_t id:{300,400}) {
        assets::Connection lift{"lift",id,0,{{2,0,2},{2,40,2}}};
        lift.buttons={{id+1,{2,0,2},0,false},{id+2,{2,40,2},1,false}};
        alternate.connections.push_back(lift);
    }
    state=snapshot();
    device(*state,300,mechanisms::Availability::closed,false);
    device(*state,400,mechanisms::Availability::open,false);
    for (std::uint64_t id : {301,302,401,402}) device(*state,id,mechanisms::Availability::open,false);
    Planner alternatives(alternate,{},Options{true,false});
    alternatives.set_mechanisms(state);
    route=alternatives.route({2,0,2},target(2,40));
    check(route.status==Status::ready && std::any_of(route.segments.begin(),route.segments.end(),
          [](auto &s){return s.action==Action::lift && s.device==400;}),
          "edge deduplication preserves different devices with identical endpoints");
}
void follow_test() {
    Route route;
    route.status=Status::ready;
    route.origin={0,0,0}; route.destination={10,0,0};
    route.segments={{{0,0,0},{5,0,0},Action::walk},
                    {{5,0,0},{5,0,0},Action::activate,false,false,100,101},
                    {{5,0,0},{10,0,0},Action::bridge,false,false,100}};
    auto followed=follow_route(route,{5,0,0});
    check(followed && has_action(*followed,Action::activate),
          "arriving at the button is not proof of activating it");
    check(!follow_route(route,{10,0,0}),
          "follow cannot skip a pending interaction or falsely declare arrival");
}
void closed_bridge_jump_tests() {
    traversal::Movement movement;
    const auto reference=movement.plan({0,0,0},{1,0,0},{});
    check(bool(reference),"movement profile supplies a same-height flight");
    const float run_reach=movement.reach(traversal::Gait::run,reference->seconds);
    const float sprint_reach=movement.reach(traversal::Gait::sprint,reference->seconds);
    const float gap=(run_reach+sprint_reach)*.5f-2*movement.body_radius;
    check(gap>run_reach && gap<sprint_reach,"test gap requires sprint according to the movement profile");
    auto scene=base();
    scene.faces={rectangle(0,8,0),rectangle(8+gap,16+gap,0)};
    bridge(scene,100,8,8+gap);
    auto state=snapshot(); device(*state,100,mechanisms::Availability::closed);
    Planner jump(scene,{},Options{true,false}); jump.set_mechanisms(state);
    auto route=jump.route({4,0,2},target(12+gap));
    check(route.status==Status::ready && std::any_of(route.segments.begin(),route.segments.end(),
          [](const auto &s){return s.action==Action::jump && s.sprint && s.device==0;}) &&
          !has_action(route,Action::bridge) && !has_action(route,Action::activate),
          "closed bridge does not suppress a legal sprint jump between permanent shores");

    auto arena=base();
    arena.faces={rectangle(0,4,0),rectangle(8,12,0)};
    bridge(arena,100,-60,0);
    auto surfaces=std::make_shared<traversal::Surfaces>(
        traversal::Surfaces{{},100,100,{},auto_camera::Terrain({})});
    // Deliberately lengthen acceleration in this test only: the short permanent
    // take-off platform cannot supply it, but an imaginary rear bridge could.
    surfaces->motion.run_accel=surfaces->motion.sprint_accel=1;
    arena.surfaces=surfaces;
    Planner optimistic(arena,{},Options{true,false});
    check(optimistic.route({2,0,2},target(10)).status==Status::ready,
          "legacy geometric control demonstrates how the rear bridge supplied run-up");
    optimistic.set_mechanisms(state);
    route=optimistic.route({2,0,2},target(10));
    check(route.status==Status::no_route && route.segments.empty(),
          "strict revalidation rejects a cached ordinary jump supported by a closed rear bridge");
}
void limit_test() {
    auto scene=two_shores();
    auto state=snapshot();
    device(*state,100,mechanisms::Availability::open);
    Options options{true,false}; options.mechanism_state_limit=1;
    Planner planner(scene,{},options); planner.set_mechanisms(state);
    auto route=planner.route({2,0,2},target(42));
    check(route.status==Status::conditions_unconfirmed && route.error=="mechanism-search-limit",
          "bounded state search reports uncertainty, never fabricated disconnection");
    check(planner.debug_stats()["progress"]["mechanism_limit"]=="states",
          "State budget failure did not identify its limiting resource");
    options.mechanism_state_limit=1000;options.mechanism_transition_limit=1;
    Planner transitions(scene,{},options);transitions.set_mechanisms(state);
    route=transitions.route({2,0,2},target(42));
    check(route.error=="mechanism-search-limit" &&
          transitions.debug_stats()["progress"]["mechanism_limit"]=="transitions",
          "Transition budget failure was not distinguished from missing state");
}
void disconnected_unknown_test() {
    auto scene = two_shores();
    // The unknown bridge reaches the second shore, but no mechanism or motion
    // edge reaches the high third platform. Its unknown state is incidental.
    scene.faces.push_back(rectangle(80, 84, 400));
    Planner planner(scene, {}, Options{true, false});
    planner.set_mechanisms(snapshot());
    auto route = planner.route({2,0,2}, target(82,400));
    check(route.status == Status::no_route && route.error == "navigation-graph-disconnected",
          "An unrelated unknown device concealed a geometric disconnection");
    check(planner.debug_stats()["progress"]["mechanism_searches"] == 0 &&
          planner.debug_stats()["progress"]["mechanism_reverse_checks"] == 0,
          "Disconnected geometry repeatedly ran a state-aware reverse search");
    const auto connectivity = planner.debug_connectivity(route.start_face, route.goal_face);
    check(connectivity["nodes"].size() == planner.node_count() &&
          connectivity["nodes"][route.start_face][4] == true &&
          connectivity["nodes"][route.start_face][5] == false &&
          connectivity["nodes"][route.goal_face][5] == true,
          "Compact connectivity diagnostics lost the directed endpoint components");
    route = planner.route({2,0,2}, target(42));
    check(route.status == Status::conditions_unconfirmed && route.error == "mechanism-state-unknown",
          "A genuinely state-dependent bridge route lost its unknown status");
}
void impossible_switch_combinations_test() {
    auto scene=two_shores();
    auto state=snapshot();device(*state,100,mechanisms::Availability::closed);
    // None of these switches opens the required bridge. Enumerating their
    // subsets must not consume the search budget before finding that fact.
    for(std::uint64_t id=200;id<211;++id) {
        scene.connections.push_back({"rope",id,0,{{1,0,2},{3,0,2}}});
        device(*state,id,mechanisms::Availability::closed);
        control(*state,id+1000,id,{2,0,2});
    }
    Options options{true,false};options.mechanism_state_limit=32;
    Planner pruned(scene,{},options);pruned.set_mechanisms(state);
    const auto route=pruned.route({2,0,2},target(42));
    check(route.status==Status::no_route && route.error=="mechanism-disconnected" &&
          pruned.debug_stats()["progress"]["mechanism_limit"]=="",
          "Irrelevant switch subsets exhausted the relaxed state-aware search");
    options.mechanism_state_heuristic=false;
    Planner baseline(scene,{},options);baseline.set_mechanisms(state);
    check(baseline.route({2,0,2},target(42)).error=="mechanism-search-limit",
          "Switch-combination regression no longer exercises the old state explosion");
}
void worker_test() {
    auto scene=std::make_shared<Scene>(two_shores());
    auto state=snapshot(); device(*state,100,mechanisms::Availability::open);
    Worker worker;
    SampleState sample;
    sample.valid=1; sample.generation=7; sample.received_ms=100;
    sample.x=2; sample.y=0; sample.z=2; sample.target=target(42);
    std::strcpy(sample.scene,"mechanism-test");
    auto wait=[&](Status expected) {
        for(int i=0;i<500;++i) {
            ++sample.received_ms;
            auto route=worker.submit(scene,sample,-1,state);
            if(route && route->status==expected) return route;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        throw std::runtime_error("mechanism worker failed to publish expected route");
    };
    wait(Status::ready);
    const auto completed_history=worker.progress_channel()->history.load();
    check(completed_history && !completed_history->empty() && completed_history->back().at("status")==int(Status::ready) &&
          completed_history->back().contains("planning") && completed_history->back().at("planning").contains("search_ms"),
          "Completed query history lost the outcome or timing before a retry");
    const auto initial_queries=worker.progress_channel()->latest.load()->queries;
    for (int i=0;i<20;++i) {
        state=std::make_shared<mechanisms::Snapshot>(*state); ++state->revision;
        if (state->devices.size()==1) device(*state,900,mechanisms::Availability::open,false);
        state->devices[1].availability=i%2 ? mechanisms::Availability::closed : mechanisms::Availability::open;
        state->devices[0].can_activate=i%2 ? mechanisms::TriState::yes : mechanisms::TriState::no;
        ++sample.received_ms;
        auto preserved=worker.submit(scene,sample,-1,state);
        check(preserved && preserved->status==Status::ready && !preserved->updating,
              "Unrelated device changes and open bridge interaction offers retain the route");
    }
    auto expired=std::make_shared<mechanisms::Snapshot>(*state); expired->stale=true;
    auto reference=worker.submit(scene,sample,-1,expired);
    check(reference && reference->mechanisms_pending && !reference->segments.empty(),
          "Expired state keeps a marked reference instead of clearing the route");
    ++sample.received_ms;
    reference=worker.submit(scene,sample,-1,state);
    check(reference && !reference->mechanisms_pending && !reference->updating,
          "Fresh same-revision state restores route without searching");
    check(worker.progress_channel()->latest.load()->queries==initial_queries,
          "Unrelated and temporary unknown states never trigger new queries");
    auto changed=std::make_shared<mechanisms::Snapshot>(*state);
    changed->revision=2; changed->devices[0].availability=mechanisms::Availability::closed;
    state=changed;
    auto invalidated=worker.submit(scene,sample,-1,state);
    check(invalidated && invalidated->updating && invalidated->mechanisms_pending,
          "Confirmed closure retains only a marked, unverified reference while replanning");
    wait(Status::no_route);
    auto before=worker.progress_channel()->latest.load()->queries;
    for(int i=0;i<10;++i) {
        state=std::make_shared<mechanisms::Snapshot>(*state);
        ++state->received_ms; ++sample.received_ms;
        worker.submit(scene,sample,-1,state);
    }
    check(worker.progress_channel()->latest.load()->queries==before,
          "unchanged semantic revision does not replan for every state poll");
    // UI expiry must not manufacture a semantic revision that aliases the
    // producer's next real update. Quality is an independent identity field.
    state=snapshot(); state->revision=3; state->stale=true;
    wait(Status::conditions_unconfirmed);
    auto recovered=snapshot(); recovered->revision=3;
    device(*recovered,100,mechanisms::Availability::open);
    state=recovered;
    worker.submit(scene,sample,-1,state);
    auto fresh=wait(Status::ready);
    check(has_action(*fresh,Action::bridge),
          "stationary player resumes after expiry followed by same-revision real state");
    worker.cancel_current();
    const auto cancelled_queries=worker.progress_channel()->latest.load()->queries;
    state=std::make_shared<mechanisms::Snapshot>(*state);
    ++state->revision;
    state->devices[0].availability=mechanisms::Availability::closed;
    sample.x+=.5f;
    ++sample.received_ms;
    check(!worker.submit(scene,sample,-1,state),
          "mechanism closure and movement do not release manual cancellation");
    state=std::make_shared<mechanisms::Snapshot>(*state);
    ++state->revision;
    state->devices[0].availability=mechanisms::Availability::open;
    for(int i=0;i<10;++i) {
        ++sample.received_ms;
        check(!worker.submit(scene,sample,-1,state),
              "mechanism reopening and repeated polls keep navigation cancelled");
    }
    auto cancelled=worker.progress_channel()->latest.load();
    check(cancelled && cancelled->cancelled && cancelled->queries==cancelled_queries,
          "polling preserves the cancellation message and does not queue a new search");
    sample.target.x=43;
    auto resumed=wait(Status::ready);
    check(resumed->target.x==43 && worker.progress_channel()->latest.load()->queries==cancelled_queries+1,
          "an actual target change resumes once using the latest mechanism state");
    auto history=worker.progress_channel()->history.load();
    check(history && !history->empty() && std::any_of(history->begin(),history->end(),[](const auto &event){
        return event.value("reason","")=="route-device-blocked" && event.value("device",0ull)==100;
    }),"History retains the exact dependent device that triggered replanning");
    sample.target={}; sample.target.status=TrackingStatus::none; ++sample.received_ms;
    worker.submit(scene,sample,-1,state);
    check(worker.progress_channel()->history.load()->size()==history->size(),
          "Tracking cancellation does not erase previous query reasons");
}
void remaining_state_tests() {
    auto states=snapshot(); device(*states,100,mechanisms::Availability::open);
    device(*states,200,mechanisms::Availability::closed);
    Route route; route.status=Status::ready; route.destination={60,0,2};
    route.segments={{{0,0,2},{40,0,2},Action::bridge,false,false,100},
                    {{40,0,2},{60,0,2},Action::walk}};
    auto remainder=follow_route(route,{45,0,2});
    states->devices[0].availability=mechanisms::Availability::closed;
    check(remainder && refresh_route_state(*remainder,states.get(),"mechanism-test",7).availability==RouteAvailability::valid,
          "A closed bridge already left behind does not affect remaining route");
    route.segments={{{0,0,2},{5,0,2},Action::jump,false,true,100,0,{100,200}}};
    states->devices[0].availability=mechanisms::Availability::open;
    auto check_state=refresh_route_state(route,states.get(),"mechanism-test",7);
    check(check_state.availability==RouteAvailability::blocked && check_state.device==200,
          "Both dynamic landing/launch deck dependencies survive route reconstruction");
    auto scene=two_shores();
    scene.connections.push_back({"platform",200,0,{{2,0,2},{42,0,2}}});
    auto s=snapshot(); device(*s,100,mechanisms::Availability::closed);
    device(*s,200,mechanisms::Availability::open,false);
    control(*s,101,100,{2,0,2});
    Planner planner(scene,{},Options{true,false}); planner.set_mechanisms(s);
    auto direct=planner.route({2,0,2},target(42));
    check(direct.status==Status::ready && has_action(direct,Action::platform) && !has_action(direct,Action::activate),
          "An already usable route is preferred over searching a bridge switch");
    s->devices[1].availability=mechanisms::Availability::blocked; ++s->revision;
    planner.set_mechanisms(s);
    auto fallback=planner.route({2,0,2},target(42));
    check(fallback.status==Status::ready && has_action(fallback,Action::activate),
          "The only route via a reachable switch is preserved as a fallback");
    s->devices[0].availability=mechanisms::Availability::open; ++s->revision;
    check(refresh_route_state(fallback,s.get(),"mechanism-test",7).availability==RouteAvailability::valid &&
          !has_action(fallback,Action::activate),"Real activation consumes the pending action without a new search");
    auto anchor=snapshot(); device(*anchor,100,mechanisms::Availability::closed);
    control(*anchor,101,100,{1.4f,1.9f,0});
    Route snapped; snapped.status=Status::ready;
    snapped.segments={{{0,0,0},{0,0,0},Action::activate,false,false,100,101},
                      {{0,0,0},{10,0,0},Action::bridge,false,false,100}};
    check(refresh_route_state(snapped,anchor.get(),"mechanism-test",7).availability==RouteAvailability::valid,
          "Control revalidation uses the same horizontal and vertical snap limits as planning");
}
void activation_follow_test() {
    auto scene=std::make_shared<Scene>(two_shores());
    auto state=snapshot(); device(*state,100,mechanisms::Availability::closed);
    control(*state,101,100,{2,0,2});
    SampleState sample; sample.valid=1; sample.generation=7; sample.received_ms=1000;
    sample.x=2; sample.z=2; sample.target=target(42); std::strcpy(sample.scene,"mechanism-test");
    Worker worker;
    std::shared_ptr<const Route> route;
    for (int i=0;i<500;++i) {
        ++sample.received_ms; route=worker.submit(scene,sample,-1,state);
        if (route && route->status==Status::ready) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    check(route && route->status==Status::ready && has_action(*route,Action::activate),
          "Worker keeps switch search for the only route");
    auto count=worker.progress_channel()->latest.load()->queries;
    state=std::make_shared<mechanisms::Snapshot>(*state); ++state->revision;
    state->devices[0].availability=mechanisms::Availability::open;
    ++sample.received_ms; route=worker.submit(scene,sample,-1,state);
    check(route && !route->updating && !route->mechanisms_pending && !has_action(*route,Action::activate) &&
          worker.progress_channel()->latest.load()->queries==count,
          "Opening the planned bridge advances the same route without recomputation");
}
void reference_and_support_tests() {
    auto scene=two_shores();
    Options options; options.gpu=false; options.allow_unconfirmed=true;
    Planner planner(scene,{},options);
    auto state=snapshot(); device(*state,100,mechanisms::Availability::unknown);
    planner.set_mechanisms(state);
    auto reference=planner.route({2,0,2},target(42));
    check(reference.status==Status::ready && reference.mechanisms_pending &&
          std::any_of(reference.segments.begin(),reference.segments.end(),[](auto &s){return s.state_pending;}),
          "Unknown device must yield a labelled reference, not a confirmed route");
    check(std::any_of(reference.segments.begin(),reference.segments.end(),[](auto &s){return !s.state_pending;}),
          "Known walking prefix must retain its confirmed presentation");
    check(planner.debug_stats()["upper_pairs"]==0,
          "Unknown bridge reference waited for exhaustive world-scale drops");
    auto repeated=planner.route({2,0,2},target(42));
    check(repeated.status==Status::ready && repeated.mechanisms_pending &&
          planner.debug_stats()["upper_pairs"]==0,
          "Cached geometry skipped staged reference search on the next query");
    auto alternative=scene;
    alternative.connections.push_back({"rope",200,0,{{2,0,2},{42,0,2}}});
    auto known=std::make_shared<mechanisms::Snapshot>(*state);
    device(*known,200,mechanisms::Availability::open,false);
    Planner preferred(alternative,{},options);preferred.set_mechanisms(known);
    const auto confirmed=preferred.route({2,0,2},target(42));
    check(confirmed.status==Status::ready && !confirmed.mechanisms_pending && has_action(confirmed,Action::rope),
          "Early reference displaced an already connected confirmed route");
    auto closed=std::make_shared<mechanisms::Snapshot>(*state);
    closed->devices[0].availability=mechanisms::Availability::closed;
    planner.set_mechanisms(closed);
    check(planner.route({2,0,2},target(42)).status!=Status::ready,
          "Reference search must never open a known closed bridge without its switch");
    control(*closed,101,100,{2,0,2}); planner.set_mechanisms(closed);
    auto activated=planner.route({2,0,2},target(42));
    check(activated.status==Status::ready && has_action(activated,Action::activate),
          "Reference mode must still visit the reachable switch on the only route");
    auto open=std::make_shared<mechanisms::Snapshot>(*state);
    open->devices[0].availability=mechanisms::Availability::open;
    refresh_route_state(reference,open.get(),scene.id,scene.generation);
    check(!reference.mechanisms_pending && std::none_of(reference.segments.begin(),reference.segments.end(),
          [](auto &s){return s.state_pending;}),"New observations must clear reference markings without replanning");

    auto with_patch=base();
    with_patch.faces={rectangle(0,8,0)};
    assets::SupportPatch patch; patch.id=0xe500000000000001ULL;
    patch.faces={rectangle(0,8,10)};
    patch.collision={{0,10,0},{8,10,4},{8,10,0},{0,10,0},{0,10,4},{8,10,4}};
    with_patch.supports.push_back(patch);
    Planner surfaces(with_patch,{},options);
    auto unknown=snapshot(); device(*unknown,patch.id,mechanisms::Availability::unknown);
    surfaces.set_mechanisms(unknown);
    check(surfaces.node_count()==1,"Unknown load conditions must not create a standing surface");
    auto active=std::make_shared<mechanisms::Snapshot>(*unknown);
    active->devices[0].availability=mechanisms::Availability::open;
    surfaces.set_mechanisms(active);
    check(surfaces.node_count()==2,"Confirmed loaded support was not materialized");
    auto upper=surfaces.route({1,10,2},target(7,10));
    check(upper.status==Status::ready && !upper.mechanisms_pending,"Active support must be walkable");
    auto inactive=std::make_shared<mechanisms::Snapshot>(*active);
    inactive->devices[0].availability=mechanisms::Availability::closed;
    check(refresh_route_state(upper,inactive.get(),with_patch.id,with_patch.generation).availability==
          RouteAvailability::blocked,"Unloading a support must invalidate its remaining route");
    surfaces.set_mechanisms(inactive);
    check(surfaces.node_count()==1,"Inactive support geometry must be removed on rebuild");
}
void disconnected_retry_test() {
    auto scene=std::make_shared<Scene>(base());
    scene->faces={rectangle(0,4,0),rectangle(400,404,0)};
    auto state=snapshot(); device(*state,100,mechanisms::Availability::unknown);
    SampleState sample;sample.valid=1;sample.generation=7;sample.received_ms=100;
    sample.x=2;sample.z=2;sample.target=target(402);
    std::strcpy(sample.scene,"mechanism-test");
    Worker worker;
    std::shared_ptr<const Route> route;
    for(int i=0;i<500;++i) {
        ++sample.received_ms; route=worker.submit(scene,sample,-1,state);
        if(route && route->status==Status::no_route) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    check(route && route->error=="navigation-graph-disconnected","Expected a geometrically disconnected fixture");
    auto before=worker.progress_channel()->latest.load()->queries;
    for(int i=0;i<20;++i) {
        state=std::make_shared<mechanisms::Snapshot>(*state);++state->revision;
        state->devices[0].availability=i%2?mechanisms::Availability::open:mechanisms::Availability::closed;
        ++sample.received_ms;worker.submit(scene,sample,-1,state);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check(worker.progress_channel()->latest.load()->queries==before,
          "Unrelated state changes restarted a geometrically impossible route");
}
void moving_deck_test() {
    auto scene=base();scene.faces={rectangle(0,4,10),rectangle(40,44,30)};
    assets::Connection platform{"platform",100,0,{{6,0,2},{38,20,2}}};
    // Actual mesh stands ten metres above its origin. Root snapping cannot
    // connect either shore; translated, authored decks and ride legs can.
    platform.platform_decks={{rectangle(4,8,10)},{rectangle(36,40,30)}};
    platform.platform_legs={{0,1},{1,0}};scene.connections={platform};
    auto state=snapshot();device(*state,100,mechanisms::Availability::open,false);
    Planner planner(scene,{},Options{true,false});planner.set_mechanisms(state);
    auto route=planner.route({2,10,2},target(42,30));
    check(route.status==Status::ready && has_action(route,Action::platform),
          "Moving platform used its model origin instead of real translated standing decks");
    auto paused=std::make_shared<mechanisms::Snapshot>(*state);
    paused->devices[0].availability=mechanisms::Availability::closed;planner.set_mechanisms(paused);
    check(planner.route({2,10,2},target(42,30)).status!=Status::ready,
          "Paused automatic platform still supplied a transport connection");
    scene.connections[0].platform_legs={{1,0}};
    Planner directed(scene,{},Options{true,false});directed.set_mechanisms(state);
    check(directed.route({2,10,2},target(42,30)).status!=Status::ready,
          "Directed platform leg acquired a fabricated return journey");
    scene.connections[0].platform_legs.clear();
    Planner no_motion(scene,{},Options{true,false});no_motion.set_mechanisms(state);
    check(no_motion.route({2,10,2},target(42,30)).status!=Status::ready,
          "Unknown motion made all potential platform poses permanent ground");
    scene.faces={rectangle(12,16,10),rectangle(40,44,30)};
    scene.connections[0].points={{6,0,2},{38,30,2}};
    scene.connections[0].platform_decks={{rectangle(4,8,0)},{rectangle(36,40,30)}};
    scene.connections[0].platform_legs={{0,1},{1,0}};
    Planner passing(scene,{},Options{true,false});passing.set_mechanisms(state);
    const auto midway=passing.route({14,10,2},target(42,30));
    const auto boarding=std::find_if(midway.segments.begin(),midway.segments.end(),
        [](const auto &segment){return segment.action==Action::platform;});
    check(midway.status==Status::ready && boarding!=midway.segments.end() && boarding->a.y>1 && boarding->a.y<29,
          "A ledge passed during motion could only board at authored endpoint stops");

    auto box=[](Point center,Point half) {
        auto mesh=assets::collision_box();
        for(auto &p:mesh)p={center.x+p.x*half.x,center.y+p.y*half.y,center.z+p.z*half.z};
        return mesh;
    };
    scene.faces={rectangle(0,4,10),rectangle(40,44,30)};
    scene.connections={platform};
    scene.connections[0].platform_collision=box({6,9.5f,2},{2,.5f,2});
    Planner physical(scene,{},Options{true,false});physical.set_mechanisms(state);
    check(physical.route({2,10,2},target(42,30)).status==Status::ready,
          "A full-width real moving collider failed to supply standing support");
    scene.connections[0].platform_collision=box({6,9.5f,2},{2,.5f,.15f});
    Planner narrow(scene,{},Options{true,false});narrow.set_mechanisms(state);
    check(narrow.route({2,10,2},target(42,30)).status!=Status::ready,
          "A deck wider than its actual collision supplied imaginary standing space");
    scene.connections[0].platform_collision=box({6,9.5f,2},{2,.5f,2});
    const auto ceiling=box({6,11,2},{3,.1f,3});
    auto &mesh=scene.connections[0].platform_collision;mesh.insert(mesh.end(),ceiling.begin(),ceiling.end());
    Planner low_headroom(scene,{},Options{true,false});low_headroom.set_mechanisms(state);
    check(low_headroom.route({2,10,2},target(42,30)).status!=Status::ready,
          "Moving collider overhead geometry was ignored by the standing body envelope");
    // Thin rim triangles cannot supply a launch point even though the joined
    // interior is wide. Cooked meshes need interior support samples too.
    auto full=box({6,9.5f,2},{2,.5f,2});
    std::vector<Point> refined;
    for(size_t i=0;i<full.size();i+=3)
        if(!(full[i].y==10 && full[i+1].y==10 && full[i+2].y==10))
            refined.insert(refined.end(),full.begin()+i,full.begin()+i+3);
    const std::array xs{4.f,4.1f,7.9f,8.f},zs{0.f,.1f,3.9f,4.f};
    for(int x=0;x<3;++x)for(int z=0;z<3;++z) {
        const Point a{xs[x],10,zs[z]},b{xs[x],10,zs[z+1]},c{xs[x+1],10,zs[z+1]},d{xs[x+1],10,zs[z]};
        refined.insert(refined.end(),{a,b,c,a,c,d});
    }
    scene.connections={platform};auto &refined_platform=scene.connections[0];
    refined_platform.platform_collision=refined;
    const auto top=assets::support_faces(refined);
    refined_platform.platform_decks={top,top};
    for(auto &face:refined_platform.platform_decks[1])for(unsigned k=0;k<face.count;++k) {
        face.points[k].x+=32;face.points[k].y+=20;
    }
    Planner triangulated(scene,{},Options{true,false});triangulated.set_mechanisms(state);
    check(triangulated.route({2,10,2},target(42,30)).status==Status::ready,
          "Fine outer triangles hid a wide connected platform interior from jump sampling");
}
void manual_transport_test() {
    auto scene=base();scene.faces={rectangle(0,4,10),rectangle(40,44,30)};
    assets::Connection platform{"platform",100,0,{{6,10,2},{38,30,2}}};
    platform.platform_motion="callable_waypoints";
    platform.platform_state_indices={4,5};
    platform.platform_decks={{rectangle(4,8,10)},{rectangle(36,40,30)}};
    platform.platform_legs={{0,1},{1,0}};
    assets::ManualPlatformAccess access;
    access.id=101;access.operation_id=200;access.from=0;access.to=1;access.position={2,10,2};
    platform.platform_access={access};scene.connections={platform};
    auto state=snapshot();device(*state,100,mechanisms::Availability::open,false);
    device(*state,200,mechanisms::Availability::closed,false);
    state->devices.back().manual_puzzle=true;
    control(*state,101,200,{2,10,2});
    auto &button=state->controls.back();button.permanent_unlock=false;button.manual_puzzle=true;
    mechanisms::InteractionRegion region;region.sphere=true;region.radius=1.2f;region.center={2,10.2f,2};
    button.regions={region};
    Planner planner(scene,{},Options{true,false});planner.set_mechanisms(state);
    auto route=planner.route({2,10,2},target(42,30));
    check(route.status==Status::ready && has_action(route,Action::platform),
          "A uniquely bound reachable control did not enable its directed manual platform");
    check(std::any_of(route.segments.begin(),route.segments.end(),[](const auto &s){return s.manual_transport;}),
          "Manual platform route omitted its source-side call instruction");
    check(planner.route({42,30,2},target(2,10)).status!=Status::ready,
          "Source-side control invented a return operation on the opposite shore");
    auto inaccessible=std::make_shared<mechanisms::Snapshot>(*state);
    inaccessible->controls[0].regions[0].center={42,30.2f,2};planner.set_mechanisms(inaccessible);
    check(planner.route({2,10,2},target(42,30)).status!=Status::ready,
          "A manual platform was used to reach its own inaccessible call control");
    auto locked=std::make_shared<mechanisms::Snapshot>(*state);
    locked->devices[1].availability=mechanisms::Availability::blocked;planner.set_mechanisms(locked);
    check(planner.route({2,10,2},target(42,30)).status!=Status::ready,
          "Known progression lock was ignored for a manual transport");
    auto missing=std::make_shared<mechanisms::Snapshot>(*state);
    missing->devices[1].availability=mechanisms::Availability::unknown;
    missing->controls[0].can_activate=mechanisms::TriState::unknown;
    planner.set_mechanisms(missing);
    check(planner.route({2,10,2},target(42,30)).status!=Status::ready,
          "Unloaded call control was promoted to confirmed eligibility");
    Options reference_options{true,false};reference_options.allow_unconfirmed=true;
    Planner reference(scene,{},reference_options);reference.set_mechanisms(missing);
    const auto unconfirmed=reference.route({2,10,2},target(42,30));
    check(unconfirmed.status==Status::ready && unconfirmed.mechanisms_pending && has_action(unconfirmed,Action::activate),
          "A configured unloaded control lost its physically reachable reference route");
    reference.set_mechanisms(locked);
    check(reference.route({2,10,2},target(42,30)).status!=Status::ready,
          "Reference transport operation bypassed a known progression lock");

    Route progress;progress.status=Status::ready;progress.destination={44,30,2};
    Segment activate;activate.a=activate.b={2,10,2};activate.action=Action::activate;
    activate.device=200;activate.control=101;activate.manual_transport=activate.manual_puzzle=true;
    Segment walk;walk.a={2,10,2};walk.b={6,10,2};
    Segment ride;ride.a={6,10,2};ride.b={38,30,2};ride.action=Action::platform;
    ride.device=100;ride.stops={0,1};ride.gates={200};
    Segment exit;exit.a=ride.b;exit.b=progress.destination;
    progress.segments={activate,walk,ride,exit};
    check(!follow_route(progress,{22,20,2}),"Distant ride proximity consumed an unvisited operation");
    auto following=follow_route(progress,{2,10,2});
    check(following && following->armed_transport==200,"Reaching actual control did not arm its ride instruction");
    following=follow_route(*following,{5,10,2});
    check(following && has_action(*following,Action::activate),"Walking to platform falsely completed its call/ride");
    check(!follow_route(*following,{22,26,2}),"Nearby parallel layer falsely acknowledged platform travel");
    following=follow_route(*following,{22,20,2});
    check(following && !has_action(*following,Action::activate) && following->completed_transports==std::vector<std::uint64_t>{200},
          "Actual directed ride did not consume its armed operation");
    check(refresh_route_state(*following,state.get(),scene.id,scene.generation).availability==RouteAvailability::valid,
          "Consumed transport operation invalidated the route midway through a ride");
    check(refresh_route_state(*following,locked.get(),scene.id,scene.generation).availability==RouteAvailability::blocked,
          "Transport traversal history overrode a real new progression lock");
}
void conditional_physical_shape_test() {
    auto scene=base();scene.faces={rectangle(0,4,0),rectangle(40,44,0)};
    assets::EffectGeometry effect;effect.id=800;effect.source_entity=700;effect.dynamic_entity=900;
    effect.transform_verified=effect.geometry_verified=effect.effect_binding_verified=effect.geometry_ready_verified=true;
    effect.faces={rectangle(4,40,0,1,3)};
    effect.evidence={{"future_prefab_collision_complete",true}};
    for(auto p:assets::collision_box())effect.collision.push_back({22+p.x*18,-.5f+p.y*.5f,2+p.z});
    scene.connections=effect_connections({effect});
    auto state=snapshot();device(*state,800,mechanisms::Availability::open,false);
    Planner supported(scene,{},Options{true,false});supported.set_mechanisms(state);
    check(supported.route({2,0,2},target(42)).status==Status::ready,
          "A verified conditional physical shape could not use generic navigation");
    for(auto &p:effect.collision)p.z=2+(p.z-2)*.1f;
    scene.connections=effect_connections({effect});
    Planner narrow(scene,{},Options{true,false});narrow.set_mechanisms(state);
    check(narrow.route({2,0,2},target(42)).status!=Status::ready,
          "Conditional geometry lost its complete-body footprint contract");
}
void manual_puzzle_region_test() {
    auto scene=two_shores();
    // Unrelated high platforms must not be exhaustively expanded before a
    // known, reachable manual puzzle on the current graph is tried.
    for(int i=0;i<100;++i)
        scene.faces.push_back(rectangle(500+i*8.f,504+i*8.f,100));
    Planner planner(scene,{},Options{true,false});
    auto state=snapshot();
    device(*state,100,mechanisms::Availability::unknown);
    state->devices[0].permanent_unlock=false;
    state->devices[0].manual_puzzle=true;
    control(*state,101,100,{1000,900,1000}); // authored origin must not determine access
    auto &button=state->controls[0];button.permanent_unlock=false;button.manual_puzzle=true;
    mechanisms::InteractionRegion region;
    region.identity="real-trigger";region.center={2,.4f,2};region.body_offset=.4f;
    region.sphere=true;region.radius=.8f;button.regions={region};
    planner.set_mechanisms(state);
    auto route=planner.route({2,0,2},target(42));
    check(route.status==Status::ready && has_action(route,Action::activate) && !route.mechanisms_pending,
          "Known manual future shape required current completion or authored-origin snap");
    check(planner.debug_stats()["upper_pairs"]==0 && planner.debug_stats()["reverse_searches"]<=4,
          "Reachable puzzle was delayed behind exhaustive world-scale detour expansion");
    check(std::any_of(route.segments.begin(),route.segments.end(),[](const auto &s){return s.manual_puzzle;}),
          "Manual puzzle condition was not preserved for route colouring");
    auto inaccessible=std::make_shared<mechanisms::Snapshot>(*state);
    inaccessible->controls[0].regions[0].center={42,.4f,2};
    planner.set_mechanisms(inaccessible);
    check(planner.route({2,0,2},target(42)).status!=Status::ready,
          "A puzzle used its own future deck to reach the operation region");
    auto no_region=std::make_shared<mechanisms::Snapshot>(*state);no_region->controls[0].regions.clear();
    planner.set_mechanisms(no_region);
    check(planner.route({2,0,2},target(42)).status!=Status::ready,
          "Missing operation region silently fell back to the entity origin");
    auto done=std::make_shared<mechanisms::Snapshot>(*state);done->devices[0].availability=mechanisms::Availability::open;
    check(refresh_route_state(route,done.get(),scene.id,scene.generation).availability==RouteAvailability::valid &&
          !has_action(route,Action::activate) &&
          std::none_of(route.segments.begin(),route.segments.end(),[](const auto &s){return s.manual_puzzle;}),
          "Observed completion did not consume the puzzle step and colouring");
    auto erased=std::make_shared<mechanisms::Snapshot>(*state);erased->devices[0].availability=mechanisms::Availability::closed;
    check(refresh_route_state(route,erased.get(),scene.id,scene.generation).availability==RouteAvailability::blocked,
          "Reversible puzzle was treated as a permanent unlock after erasure");
}
}
int main() {
    try {
        door_tests();
        reference_and_support_tests();
        disconnected_retry_test();
        impossible_switch_combinations_test();
        manual_puzzle_region_test();
        moving_deck_test();
        manual_transport_test();
        conditional_physical_shape_test();
        lift_floor_tests();
        state_tests();
        chain_tests();
        directed_trap_test();
        dependency_and_alternative_tests();
        disconnected_unknown_test();
        follow_test(); closed_bridge_jump_tests(); limit_test(); worker_test(); remaining_state_tests(); activation_follow_test();
        std::cout<<"mechanism navigation tests passed\n";
        return 0;
    } catch(const std::exception &error) {
        std::cerr<<error.what()<<'\n'; return 1;
    }
}
