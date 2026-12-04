#include "planner.hpp"
#include "follow.hpp"
#include "worker.hpp"
#include "route_state.hpp"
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
void lift_floor_tests() {
    auto scene=base();
    scene.faces={rectangle(0,4,0),rectangle(0,4,20),rectangle(0,4,40)};
    assets::Connection lift{"lift",800,0,{{2,0,2},{2,20,2},{2,40,2}}};
    lift.buttons={{801,{2,0,2},0,false},{802,{2,20,2},1,false},{803,{2,40,2},2,false}};
    scene.connections.push_back(lift);
    Planner planner(scene,{},Options{true,false});
    auto states=snapshot();device(*states,800,mechanisms::Availability::open,false);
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
}
int main() {
    try {
        lift_floor_tests(); state_tests(); chain_tests(); directed_trap_test(); dependency_and_alternative_tests();
        follow_test(); closed_bridge_jump_tests(); limit_test(); worker_test(); remaining_state_tests(); activation_follow_test();
        std::cout<<"mechanism navigation tests passed\n";
        return 0;
    } catch(const std::exception &error) {
        std::cerr<<error.what()<<'\n'; return 1;
    }
}
