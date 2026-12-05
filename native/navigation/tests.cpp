#include "planner.hpp"
#include "worker.hpp"
#include "test_progress_gate.hpp"
#include "follow.hpp"
#include "assets/supports.hpp"
#include <iostream>
#include <cstring>
#include <thread>
using namespace endfield_map;
using namespace endfield_map::navigation;
namespace {
void check(bool ok, const char *why) {
    if (!ok)
        throw std::runtime_error(why);
}
assets::NavigationFace square(float x, float y, float z, float size = 4) {
    assets::NavigationFace f;
    f.count = 4;
    f.points = {Point{x, y, z}, Point{x + size, y, z}, Point{x + size, y, z + size}, Point{x, y, z + size}};
    return f;
}
Scene scene() {
    Scene s;
    s.id = "test";
    s.generation = 1;
    s.revision = 1;
    return s;
}
TrackingTarget target(float x, float y, float z, bool custom = false, int tier = -1) {
    TrackingTarget t;
    t.status = TrackingStatus::tracked;
    t.x = x;
    t.y = y;
    t.z = z;
    t.custom = custom;
    t.tier = tier;
    std::strcpy(t.key, "test-key");
    std::strcpy(t.scene, "test");
    return t;
}
assets::Json box(int id, int index, float height) {
    assets::Json shape = {{"shapeType", 1},
                          {"position", {{"x", 2}, {"y", height + .5f}, {"z", 2}}},
                          {"rotation", {{"x", 0}, {"y", 0}, {"z", 0}}},
                          {"size", {{"x", 6}, {"y", 2}, {"z", 6}}}};
    return {{"mapRegionId", id}, {"tierIndex", index}, {"shapeList", assets::Json::array({shape})}};
}
void solid_box(Scene &s, Point low, Point high) {
    std::array<Point, 8> p{Point{low.x, low.y, low.z},    Point{high.x, low.y, low.z},
                           Point{high.x, high.y, low.z},  Point{low.x, high.y, low.z},
                           Point{low.x, low.y, high.z},   Point{high.x, low.y, high.z},
                           Point{high.x, high.y, high.z}, Point{low.x, high.y, high.z}};
    std::vector<assets::Vertex> mesh;
    for (auto face : {std::array{0, 1, 2, 3}, std::array{4, 7, 6, 5}, std::array{0, 4, 5, 1},
                      std::array{3, 2, 6, 7}, std::array{0, 3, 7, 4}, std::array{1, 5, 6, 2}})
        for (int i : {face[0], face[1], face[2], face[0], face[2], face[3]})
            mesh.push_back({p[i], 0});
    auto surfaces = std::make_shared<traversal::Surfaces>(
        traversal::Surfaces{{}, 1000, 1000, {}, auto_camera::Terrain({})});
    surfaces->obstacles = std::make_shared<traversal::Obstacles>(
        traversal::Obstacles{{}, 1000, 1000, auto_camera::Terrain({}, mesh)});
    s.surfaces = surfaces;
}
void dynamic_step_tests() {
    auto build=[](float rise=.266f,float depth=.55f,float width=4.f,float gap=0.f) {
        auto s=scene();
        assets::SupportPatch patch;patch.id=0xe500000000000001ULL;
        auto quad=[&](Point a,Point b,Point c,Point d) {
            for(auto p:{a,c,b,a,d,c})patch.collision.push_back(p);
        };
        constexpr int count=10;
        s.faces={square(0,0,0),square(4+count*(depth+gap),count*rise,0)};
        for(int i=0;i<count;++i) {
            const float x=4+i*(depth+gap),y=(i+1)*rise;
            quad({x,y,0},{x+depth,y,0},{x+depth,y,width},{x,y,width});
            quad({x,y-rise,0},{x,y-rise,width},{x,y,width},{x,y,0});
        }
        patch.faces=assets::support_faces(patch.collision);s.supports.push_back(std::move(patch));
        return s;
    };
    auto observed=[] {
        auto state=std::make_shared<mechanisms::Snapshot>();
        state->scene="test";state->generation=1;state->stale=false;
        mechanisms::DeviceState d;d.id=0xe500000000000001ULL;d.availability=mechanisms::Availability::open;
        state->devices.push_back(d);return state;
    };
    auto stairs=build();
    const auto &mesh=stairs.supports[0].collision;
    assets::SupportFootprintIndex footprint(mesh);
    check(!footprint.contains({5.375f,.798f,2},.35f) &&
           footprint.contains_steps({5.375f,.798f,2},.35f,.39f),
          "A real narrow tread must share continuous footprint coverage with adjacent legal steps");
    auto skinny=build(.266f,.55f,.5f);
    check(!assets::SupportFootprintIndex(skinny.supports[0].collision).contains_steps({5.375f,.798f,.25f},.35f,.39f),
          "Step coverage widened a genuinely narrow suspended surface");
    auto gapped=build(.266f,.55f,4.f,.03f);
    check(!assets::SupportFootprintIndex(gapped.supports[0].collision).contains_steps({5.435f,.798f,2},.35f,.39f),
          "Step footprint union covered an actual gap between treads");
    auto too_high=build(.6f);
    check(!assets::SupportFootprintIndex(too_high.supports[0].collision).contains_steps({5.375f,1.8f,2},.35f,.39f),
          "A step exceeding the existing climb limit supplied footprint coverage");
    auto neck_floor=[](float half_width) {
        std::vector<Point> triangles;
        auto top=[&](float left,float right,float half) {
            for(auto p:{Point{left,0,-half},Point{right,0,half},Point{right,0,-half},
                        Point{left,0,-half},Point{left,0,half},Point{right,0,half}})triangles.push_back(p);
        };
        top(0,1,.5f);top(1,1.1f,half_width);top(1.1f,2.1f,.5f);
        return triangles;
    };
    auto narrow_neck=neck_floor(.25f);
    assets::SupportFootprintIndex neck_footprint(narrow_neck);
    check(neck_footprint.contains({.6f,0,0},.35f) && neck_footprint.contains({1.5f,0,0},.35f) &&
          !assets::support_corridor_contains(assets::support_faces(narrow_neck),{.6f,0,0},{1.5f,0,0},.35f,.39f),
          "Safe endpoint disks concealed a narrow suspended neck during the walk");
    check(assets::support_corridor_contains(assets::support_faces(neck_floor(.4f)),
              {.6f,0,0},{1.5f,0,0},.35f,.39f),
          "Continuous full-width floor was rejected by swept footprint coverage");
    auto crowded=assets::support_faces(neck_floor(.4f));
    auto offset=assets::support_faces(neck_floor(.4f));
    for(int i=0;i<500;++i)for(auto face:offset) {
        for(unsigned k=0;k<face.count;++k)face.points[k].x+=10.f+float(i)*.01f;
        crowded.push_back(face);
    }
    check(assets::support_corridor_contains(crowded,{.6f,0,0},{1.5f,0,0},.35f,.39f),
          "Unrelated triangles in the spatial cell changed local floor coverage");
    auto large_floor=square(-20,0,-20,40);
    check(assets::support_corridor_contains({large_floor},{0,0,0},{1,0,1},.35f,.39f),
          "A large covering polygon was discarded because its vertices are outside the corridor");
    Options options;options.gpu=false;
    auto neck_scene=scene();assets::SupportPatch neck_patch;neck_patch.id=0xe500000000000001ULL;
    neck_patch.collision=narrow_neck;neck_patch.faces=assets::support_faces(narrow_neck);
    neck_scene.supports.push_back(neck_patch);
    Planner neck(neck_scene,{},options);neck.set_mechanisms(observed());
    const auto neck_graph=neck.debug_graph();
    check(std::none_of(neck_graph["edges"].begin(),neck_graph["edges"].end(),[&](const auto &e) {
        const float a=neck_graph["nodes"][e[0].template get<size_t>()][0];
        const float b=neck_graph["nodes"][e[1].template get<size_t>()][0];
        return e[2]==int(Action::walk) && ((a<1 && b>1.1f)||(b<1 && a>1.1f));
    }),"A step-walk shortcut crossed a narrow neck between two wide platforms");
    Planner planner(stairs,{},options);planner.set_mechanisms(observed());
    auto route=planner.route({2,0,2},target(11,2.66f,2));
    check(route.status==Status::ready && std::all_of(route.segments.begin(),route.segments.end(),
              [](const auto &s){return s.action==Action::walk;}),
          "Confirmed dynamic stairs require ordinary walk edges instead of invented jumps");
    solid_box(stairs,{6,-2,-2},{6.2f,10,6});
    Planner wall(stairs,{},options);wall.set_mechanisms(observed());
    check(wall.route({2,0,2},target(11,2.66f,2)).status!=Status::ready,
          "Step-up clearance passed through a full-height wall");
    auto roofed=build();solid_box(roofed,{4,1.3f,-2},{10,1.5f,6});
    Planner roof(roofed,{},options);roof.set_mechanisms(observed());
    const auto graph=roof.debug_graph();
    check(std::none_of(graph["edges"].begin(),graph["edges"].end(),[](const auto &e) {
              return e[2]==int(Action::walk) && ((e[0]==0 && e[1]!=0)||(e[1]==0 && e[0]!=0));
          }),"Step-up body lift ignored a low ceiling");
}
void static_ground_walk_tests() {
    auto s=scene();s.faces={square(0,0,0),square(16,0,0)};
    assets::SupportPatch patch;patch.id=0xe50000000000000aULL;
    patch.provenance={{"source","authored-static-base-partition"}};
    patch.activation={{"kind","always"}};
    for(float x:{4.f,8.f,12.f})
        for(auto p:{Point{x,0,0},Point{x,0,4},Point{x+4,0,4},
                    Point{x,0,0},Point{x+4,0,4},Point{x+4,0,0}})patch.collision.push_back(p);
    patch.faces=assets::support_faces(patch.collision);
    assets::merge_coplanar_support_faces(patch.faces);
    check(patch.faces.size()==1,"Static connection fixture did not form a large merged floor");
    s.supports.push_back(patch);
    auto state=std::make_shared<mechanisms::Snapshot>();state->scene=s.id;state->generation=s.generation;
    state->stale=false;mechanisms::DeviceState d;d.id=patch.id;d.availability=mechanisms::Availability::open;
    state->devices.push_back(d);
    Options options;options.gpu=false;
    Planner planner(s,{},options);planner.set_mechanisms(state);
    const auto route=planner.route({10,0,2},target(18,0,2));
    check(route.status==Status::ready && std::all_of(route.segments.begin(),route.segments.end(),
              [](const auto &segment){return segment.action==Action::walk;}),
          "Recovered static ground failed to attach the current position to authored navigation");
    solid_box(s,{11,-1,-5},{11.5f,10,9});
    Planner blocked(s,{},options);blocked.set_mechanisms(state);
    check(blocked.route({10,0,2},target(18,0,2)).status!=Status::ready,
          "Static ground connectivity optimization bypassed a real full-height obstacle");

    // Different static model IDs may share connectivity only while both are
    // present. Removing an instance must rebuild it, not leave a cached union.
    auto adjacent=scene();adjacent.faces={square(0,0,0),square(28,0,0)};
    auto both=std::make_shared<mechanisms::Snapshot>(*state);both->devices.clear();
    for(unsigned index=0;index<2;++index) {
        auto part=patch;part.id+=index;part.collision.clear();
        const float x=4.f+12.f*index;
        for(auto p:{Point{x,0,0},Point{x,0,4},Point{x+12,0,4},
                    Point{x,0,0},Point{x+12,0,4},Point{x+12,0,0}})part.collision.push_back(p);
        part.faces=assets::support_faces(part.collision);
        adjacent.supports.push_back(std::move(part));
        auto present=d;present.id=patch.id+index;both->devices.push_back(present);
    }
    Planner separate(adjacent,{},options);separate.set_mechanisms(both);
    check(separate.route({10,0,2},target(30,0,2)).status==Status::ready,
          "Adjacent static model instances lost their walk connection");
    auto removed=std::make_shared<mechanisms::Snapshot>(*both);
    removed->devices.back().availability=mechanisms::Availability::closed;
    separate.set_mechanisms(removed);
    check(separate.route({10,0,2},target(30,0,2)).status!=Status::ready,
          "Static connectivity survived removal of its supporting model");
}
void airborne_target_tests() {
    Options options;
    options.gpu = false;
    {
        auto s=scene();s.faces={square(0,0,0),square(4,0,0)};
        s.faces[0].neighbours[1]=-2;s.faces[1].neighbours[3]=-6; // opposite tile boundaries
        for(unsigned face=0;face<2;++face)
            for(auto tri:{std::array{0,1,2},std::array{0,2,3}}) {
                for(int corner:tri) {auto p=s.faces[face].points[corner];p.y=2;s.triangles.push_back(p);}
                s.owners.push_back(face);
            }
        Planner p(s,{},options);
        auto r=p.route({1,2,2},target(7,6,2));
        check(r.status==Status::ready && r.endpoint==Endpoint::nearby && r.destination.x>4,
              "airborne approach validates the detailed support height, not the coarse polygon centre");
        for(size_t i=1;i<r.segments.size();++i) {
            auto a=r.segments[i-1].b,b=r.segments[i].a;
            check(std::hypot(a.x-b.x,a.y-b.y,a.z-b.z)<.02f,
                  "walk portals retain continuous detailed height along an airborne approach");
        }
    }
    {
        auto s=scene();
        auto append=[&](float x,float z) {
            const int i=int(s.faces.size());
            auto face=square(x,0,z);
            if (i) {
                const auto previous=s.faces.back().points[0];
                const int side=x>previous.x ? 1 : x<previous.x ? 3 : z>previous.z ? 2 : 0;
                s.faces.back().neighbours[side]=i;
                face.neighbours[(side+2)%4]=i-1;
            }
            s.faces.push_back(face);
        };
        append(40,0);
        for(int z=4;z<=100;z+=4) append(40,float(z));
        for(int x=36;x>=0;x-=4) append(float(x),100);
        for(int z=96;z>=0;z-=4) append(0,float(z));
        s.faces.push_back(square(0,30,0)); // closest platform cannot be reached from below
        auto limited=options;limited.target_flight_limit=0;
        Planner p(s,{},limited);
        const auto r=p.route({42,0,2},target(2,40,2));
        check(r.status==Status::ready && r.endpoint==Endpoint::nearby &&
              std::hypot(r.destination.x-2,r.destination.y-40,r.destination.z-2)<52.01f && r.distance>100,
              "airborne approach prioritizes a closer reachable band over a distant shortcut");
    }
    {
        auto s = scene();
        s.faces = {square(0,0,0,20)};
        Planner p(s, {}, options);
        const auto t=target(10,40,10);
        auto r=p.route({1,0,1},t);
        check(r.status == Status::ready && r.endpoint == Endpoint::nearby,
              "floating target uses a reachable approach instead of no surface");
        check(r.target.y == 40 && r.destination.y == 0 && !r.segments.empty(),
              "approach preserves the real target and ends on the floor");
        auto arrived=follow_route(r,r.destination);
        check(arrived && arrived->endpoint == Endpoint::nearby && arrived->target.y == 40,
              "approach arrival never changes the target to a ground point");
    }
    {
        auto s=scene();
        s.faces={square(0,0,0,20),square(0,300,0,20)};
        options.target_flight_limit=0;
        Planner p(s,{},options);
        auto r=p.route({1,0,1},target(10,325,10));
        check((r.status==Status::ready || r.status==Status::arrived) && r.endpoint==Endpoint::nearby && r.destination.y==0,
              "unreachable nearest upper floor falls back to an actually reachable platform");
        check(r.target_search_limited,"bounded flight search is reported without claiming collection feasibility");
    }
    {
        auto s=scene(); s.faces={square(0,0,0,20)};
        options.target_flight_limit=4096;
        Planner p(s,{},options);
        auto r=p.route({1,0,1},target(10,3.2f,10));
        check(r.status==Status::ready && r.endpoint==Endpoint::flight && !r.final_arc.empty(),
              "vertical jump can touch a floating target and land on its original platform");
        check(r.target.y==3.2f && r.destination.y==0,"flight keeps collectible altitude separate from landing");
        auto at_launch=follow_route(r,r.final_arc.front());
        check(at_launch && at_launch->status==Status::ready,"being at an in-place jump landing is not completion");
        auto peak=*std::max_element(r.final_arc.begin(),r.final_arc.end(),[](auto a,auto b){return a.y<b.y;});
        auto jumping=follow_route(*at_launch,peak);
        check(jumping && jumping->final_transition_started,"actual airborne progress records the terminal jump");
        auto landed=follow_route(*jumping,r.destination);
        check(landed && landed->status==Status::arrived,"arrival follows the terminal jump and safe landing");
    }
    {
        auto s=scene(); s.faces={square(0,0,0,4),square(6,0,0,4)};
        Planner p(s,{},options);
        auto r=p.route({2,0,2},target(5,3.2f,2));
        check(r.status==Status::ready && r.endpoint==Endpoint::flight && r.final_arc.size()>24,
              "gap target routes through a jump arc with a real landing");
        solid_box(s,{4.4f,0,-10},{5.6f,10,10});
        Planner blocked(s,{},options);
        auto b=blocked.route({2,0,2},target(5,3.2f,2));
        check((b.status==Status::ready || b.status==Status::arrived) && b.endpoint==Endpoint::nearby,
              "wall through collection arc rejects flight but retains a reachable approach");
        check(!b.target_visible,"a blocked target ray is not advertised as a clear flight corridor");
    }
    {
        auto s=scene(); s.faces={square(0,20,0,4),square(6,0,0,4)};
        Planner p(s,{},options);
        auto r=p.route({2,20,2},target(5.9f,10,2));
        check(r.status==Status::ready && r.endpoint==Endpoint::flight &&
              r.segments.back().action==Action::drop && r.destination.y==0,
              "floating target below a ledge supports a directed drop through it with a real landing");
    }
    {
        auto s=scene(); s.faces={square(0,0,0,20)};
        Planner p(s,{},options);
        auto normal=p.route({1,0,1},target(10,0,10));
        check(normal.endpoint==Endpoint::ground && normal.status==Status::ready,
              "ordinary grounded goals retain the existing endpoint policy");
        auto custom=p.route({1,0,1},target(100,0,100,true));
        check(custom.status==Status::no_target_surface,"zero-height custom pin is never silently assigned an approach floor");
    }
}
void tests() {
    airborne_target_tests();
    {
        auto s = std::make_shared<Scene>(scene());
        // Expensive disconnected search gives the foreground thread an active
        // request to cancel, rather than only cancelling an already-ready path.
        for (int x = 0; x < 30; x++)
            for (int z = 0; z < 30; z++)
                s->faces.push_back(square(float(x * 5), float((x + z) % 7) * 5, float(z * 5)));
        SampleState sample;
        sample.valid = 1;
        sample.generation = 1;
        sample.received_ms = 1;
        sample.x = 1;
        sample.z = 1;
        sample.target = target(146, 10, 146);
        test::ProgressGate gate;
        Options options;
        options.gpu = false;
        Worker worker(options, [&](const Progress &p) { gate.observe(p); });
        test::ProgressGate::Guard release{gate};
        worker.submit(s, sample, -1);
        check(gate.wait(), "active planning progress must be observable before completion");
        worker.cancel_current();
        gate.release();
        auto cancelled = worker.progress_channel()->latest.load();
        check(cancelled && cancelled->cancelled && !cancelled->active,
              "active planning cancellation published");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        ++sample.received_ms;
        check(!worker.submit(s, sample, -1), "in-flight cancelled result cannot leak to the UI");
        check(worker.progress_channel()->latest.load()->cancelled,
              "late progress cannot overwrite cancellation");
    }
    {
        auto s = scene();
        s.faces = {square(0, 0, 0), square(5, 0, 0)};
        solid_box(s, {4.4f, 0, -10}, {4.6f, .6f, 10});
        Planner railing(s);
        auto clear = railing.route({2, 0, 2}, target(7, 0, 2));
        check(clear.status == Status::ready && clear.needs_check &&
                  std::any_of(clear.segments.begin(), clear.segments.end(),
                              [](auto e) { return e.action == Action::jump; }),
              "normal jump can clear a real low railing without changing jump height");
        solid_box(s, {3.8f, 0, -10}, {5.2f, 4, 10});
        Planner cabinet(s);
        auto denied = cabinet.route({2, 0, 2}, target(7, 0, 2));
        check(denied.status == Status::no_route && denied.segments.empty(),
              "a solid high cabinet blocks a jump even when the navigation gap is reachable");

        s.faces[0] = square(0, 8, 0);
        solid_box(s, {4.4f, -1, -10}, {4.6f, 12, 10});
        Planner walled_drop(s);
        denied = walled_drop.route({2, 8, 2}, target(7, 0, 2));
        check(denied.status == Status::no_route && denied.segments.empty(),
              "a real wall blocks downward traversal as well as ordinary jumping");
    }
    {
        auto s = scene();
        s.faces = {square(0, 0, 0), square(5, 0, 0), square(0, 0, 4), square(5, 0, 4)};
        s.faces[0].neighbours[2] = 2;
        s.faces[2].neighbours[0] = 0;
        s.faces[1].neighbours[2] = 3;
        s.faces[3].neighbours[0] = 1;
        solid_box(s, {4.4f, -1, -10}, {4.6f, 4, 3.5f});
        Planner detour(s);
        auto r = detour.route({2, 0, 2}, target(7, 0, 2));
        check(r.status == Status::ready &&
                  std::any_of(r.segments.begin(), r.segments.end(),
                              [](auto e) { return e.action == Action::jump && (e.a.z > 4 || e.b.z > 4); }),
              "blocking one launch does not remove a legal route around the wall end");
    }
    {
        auto arena = [](bool filled) {
            auto s = scene();
            std::map<std::pair<int, int>, int> ids;
            for (int z = 0; z <= 5; ++z)
                for (int x = -3; x <= 0; ++x)
                    if (filled || x == -3 || x == 0 || z == 5) {
                        ids[{x, z}] = int(s.faces.size());
                        s.faces.push_back(square(x * 4.f, 0, z * 4.f));
                    }
            constexpr std::array<std::pair<int, int>, 4> neighbours{{{0, -1}, {1, 0}, {0, 1}, {-1, 0}}};
            for (auto [coord, id] : ids)
                for (unsigned k = 0; k < neighbours.size(); ++k) {
                    auto key =
                        std::pair{coord.first + neighbours[k].first, coord.second + neighbours[k].second};
                    if (auto it = ids.find(key); it != ids.end())
                        s.faces[id].neighbours[k] = it->second;
                }
            s.faces.push_back(square(5, 0, 0));
            auto surfaces = std::make_shared<traversal::Surfaces>(
                traversal::Surfaces{{}, 100, 100, {}, auto_camera::Terrain({})});
            // A deliberately slower acceleration profile makes the required
            // continuous run-up cross a gap whose two ends share a U-shaped
            // walking component. Production movement values stay unchanged.
            surfaces->motion.run_accel = surfaces->motion.sprint_accel = 1;
            s.surfaces = surfaces;
            return s;
        };
        auto filled = arena(true);
        Planner supported(filled);
        check(supported.route({2, 0, 2}, target(7, 0, 2)).status == Status::ready,
              "a continuously supported acceleration path permits the jump");
        auto hollow = arena(false);
        Planner unsupported(hollow);
        auto denied = unsupported.route({2, 0, 2}, target(7, 0, 2));
        check(denied.status == Status::no_route && denied.segments.empty(),
              "same-component run-up endpoints cannot conceal an unsupported gap between them");
    }
    {
        auto s = scene();
        s.faces = {square(0, 0, 0), square(30.2f, 6, 11)};
        assets::Connection bridge{"bridge", 77, 0, {{2, 0, 2}, {32, 6, 13}}};
        bridge.deck.resize(3);
        for (auto &f : bridge.deck)
            f.count = 4;
        // A bent rising deck, with two diagonal internal portals. The display
        // endpoints alone cannot describe its walkable route through the gap.
        bridge.deck[0].points = {Point{4.2f, 0, 1}, Point{14, 2, 1}, Point{12, 2, 3}, Point{4.2f, 0, 3}};
        bridge.deck[1].points = {Point{14, 2, 1}, Point{14, 4, 12}, Point{12, 4, 14}, Point{12, 2, 3}};
        bridge.deck[2].points = {Point{14, 4, 12}, Point{30, 6, 12}, Point{30, 6, 14}, Point{12, 4, 14}};
        bridge.deck[0].neighbours[1] = 1;
        bridge.deck[1].neighbours[3] = 0;
        bridge.deck[1].neighbours[1] = 2;
        bridge.deck[2].neighbours[3] = 1;
        s.connections.push_back(bridge);
        Planner p(s);
        auto r = p.route({2, 0, 2}, target(32, 6, 13));
        check(r.status == Status::ready && r.needs_check,
              "authored bent rising bridge deck connects two separated shores conditionally");
        check(std::any_of(r.segments.begin(), r.segments.end(),
                          [](auto e) {
                              return e.action == Action::bridge && e.b.x >= 12 && e.b.x <= 14 && e.b.z > 9;
                          }),
              "bridge route follows its bend instead of joining display endpoints directly");
        for (auto e : r.segments)
            if (e.action == Action::bridge)
                check(e.needs_check && e.device == 77,
                      "bridge shore links and deck walking retain their trigger condition and identity");
        auto reverse = p.route({32, 6, 13}, target(2, 0, 2));
        check(reverse.status == Status::ready && reverse.needs_check,
              "conditional bridge deck is walkable in both directions");
        auto on_bridge = p.route({13, 3, 7}, target(13, 3.2f, 8));
        check(on_bridge.status == Status::arrived || on_bridge.status == Status::ready,
              "tracking and player positions may be on the bridge deck itself");
        check(!on_bridge.segments.empty() && std::all_of(on_bridge.segments.begin(), on_bridge.segments.end(),
                                                         [](auto e) {
                                                             return e.action == Action::bridge &&
                                                                    e.needs_check && e.device == 77;
                                                         }),
              "same-face bridge walking never becomes an unconditional ordinary walk");

        auto barriers = std::make_shared<traversal::Surfaces>(
            traversal::Surfaces{{}, 100, 100, {}, auto_camera::Terrain({})});
        barriers->walls.push_back({-100, 7, 100, 7, -10, 100, 1, 1});
        s.surfaces = barriers;
        Planner blocked(s);
        auto denied = blocked.route({2, 0, 2}, target(32, 6, 13));
        check(denied.status != Status::ready && denied.status != Status::arrived,
              "known air wall through a bridge prevents a complete traversal");
        s.surfaces.reset();
        s.connections[0].deck.clear();
        Planner no_deck(s);
        check(no_deck.route({2, 0, 2}, target(32, 6, 13)).status == Status::no_route,
              "bridge display endpoints without authored deck cannot fabricate a connection");
        s.connections[0].kind = "unsupported-device";
        Planner unknown(s);
        check(unknown.route({2, 0, 2}, target(32, 6, 13)).status == Status::no_route,
              "unknown device kinds cannot silently become assisted jumps");
    }
    {
        auto s = scene();
        s.faces = {square(0, 0, 0), square(20.2f, 1.5f, 0), square(1000, 0, 0), square(1005, 0, 0)};
        assets::Connection bridge{"bridge", 88, 0, {{4.2f, 0, 2}, {20, 0, 2}}};
        auto deck = square(4.2f, 0, 1);
        deck.points = {Point{4.2f, 0, 1}, Point{20, 0, 1}, Point{20, 0, 3}, Point{4.2f, 0, 3}};
        bridge.deck.push_back(deck);
        s.connections.push_back(bridge);
        Planner p(s);
        auto r = p.route({2, 0, 2}, target(22, 1.5f, 2));
        check(r.status == Status::ready && r.needs_check,
              "bridge endpoint below its shore can use a physically reachable upward jump");
        check(std::any_of(r.segments.begin(), r.segments.end(),
                          [](auto e) {
                              return e.action == Action::jump && e.b.y - e.a.y > 1.4f && e.device == 88 &&
                                     e.needs_check;
                          }),
              "raised bridge shore is reached by conditional jump, not a stretched walking snap");
        auto graph = p.debug_graph();
        check(std::none_of(graph["edges"].begin(), graph["edges"].end(),
                           [](const auto &e) { return e.at(0) == 2 && e.at(1) == 3; }),
              "a locally reachable bridge route does not eagerly build unrelated air transitions");
        auto reverse = p.route({22, 1.5f, 2}, target(2, 0, 2));
        check(reverse.status == Status::ready && std::any_of(reverse.segments.begin(), reverse.segments.end(),
                                                             [](auto e) {
                                                                 return e.action == Action::drop &&
                                                                        e.a.y - e.b.y > 1.4f &&
                                                                        e.device == 88 && e.needs_check;
                                                             }),
              "reverse bridge access remains a directed conditional descent");
        auto remote = p.route({1002, 0, 2}, target(1007, 0, 2));
        check(remote.status == Status::ready && std::any_of(remote.segments.begin(), remote.segments.end(),
                                                            [](auto e) { return e.action == Action::jump; }),
              "later targets can still request complete air expansion after a bridge-only query");
        s.faces[1] = square(20.2f, .75f, 0);
        Planner step_too_high(s);
        auto step = step_too_high.route({2, 0, 2}, target(22, .75f, 2));
        check(step.status == Status::ready && std::any_of(step.segments.begin(), step.segments.end(),
                                                          [](auto e) {
                                                              return e.action == Action::jump &&
                                                                     e.b.y - e.a.y > .7f && e.device == 88;
                                                          }),
              "bridge snap search height does not turn a high shore into a walking step");
        s.faces[1] = square(20.2f, 3, 0);
        Planner too_high(s);
        auto denied = too_high.route({2, 0, 2}, target(22, 3, 2));
        check(denied.status == Status::no_route && denied.segments.empty(),
              "bridge cannot climb a shore higher than normal jumping permits");
    }
    {
        auto s = scene();
        // Put the remote pair first in asset order: the first query should still
        // check its own endpoints first, and retain the remote launches for later.
        s.faces = {square(10000, 0, 0), square(10005, 0, 0), square(0, 0, 0), square(5, 0, 0)};
        for (int i = 0; i < 12; ++i)
            s.faces.push_back(square(100.f + i * 100.f, 0, 0));
        Planner p(s);
        auto first = p.route({2, 0, 2}, target(7, 0, 2));
        check(first.status == Status::ready &&
                  std::any_of(first.segments.begin(), first.segments.end(),
                              [](auto e) { return e.action == Action::jump && e.b.x > e.a.x; }),
              "endpoint-ordered air batches find the first directed jump");
        auto partial = p.debug_graph();
        check(std::none_of(partial["edges"].begin(), partial["edges"].end(),
                           [](const auto &e) { return e.at(0) == 0 && e.at(1) == 1; }),
              "a complete local route leaves distant ordinary air launches unvisited");
        auto second = p.route({10002, 0, 2}, target(10007, 0, 2));
        check(second.status == Status::ready && std::any_of(second.segments.begin(), second.segments.end(),
                                                            [](auto e) {
                                                                return e.action == Action::jump &&
                                                                       e.a.x > 10000 && e.b.x > e.a.x;
                                                            }),
              "a later target resumes the retained air cursor and reaches its unvisited jump");
    }
    {
        auto s = scene();
        s.faces = {square(0, 0, 0), square(20, 0, 0)};
        s.connections.push_back({"platform", 99, 0, {{7, 0, 2}, {17, 0, 2}}});
        Planner p(s);
        auto r = p.route({2, 0, 2}, target(22, 0, 2));
        check(r.status == Status::ready && r.needs_check,
              "platform centres use reachable boarding approaches");
        s.connections[0].points = {{10, 0, 2}, {14, 0, 2}};
        Planner distant(s);
        check(distant.route({2, 0, 2}, target(22, 0, 2)).status == Status::no_route,
              "platform boarding cannot bridge an arbitrary empty gap");
    }
    {
        auto s = scene();
        s.faces = {square(0, 320, 0, 8), square(10, 0, 0, 8)};
        Planner p(s);
        auto r = p.route({4, 320, 4}, target(14, 0, 4));
        check(r.status == Status::ready && r.needs_check, "hundreds of metres downward candidate");
        check(std::any_of(r.segments.begin(), r.segments.end(),
                          [](auto e) { return e.action == Action::drop && e.a.y - e.b.y > 300; }),
              "full-height search retains directed drop");
        check(p.route({14, 0, 4}, target(4, 320, 4)).status == Status::no_route,
              "large drop is never a reverse upward jump");
        auto barriers = std::make_shared<traversal::Surfaces>(
            traversal::Surfaces{{}, 500, 500, {}, auto_camera::Terrain({})});
        barriers->walls.push_back({9, -100, 9, 100, -10, 400, 1, 1});
        s.surfaces = barriers;
        Planner walled(s);
        check(walled.route({4, 320, 4}, target(14, 0, 4)).status == Status::no_route,
              "long drops still reject known active air walls");
        s.surfaces.reset();
        s.faces.push_back(square(-100, 160, -100, 220));
        Planner obstructed(s);
        check(obstructed.route({4, 320, 4}, target(14, 0, 4)).status == Status::no_route,
              "swept fall cannot skip a middle floor");
    }
    {
        auto s = scene();
        s.faces.push_back(square(0, 320, 0, 8));
        // The only route begins by descending below the target, follows a long
        // connected corridor, then ascends at its far end. Neither a local
        // player/target radius nor searching only above the goal can find it.
        constexpr int tiles = 64;
        for (int i = 0; i < tiles; ++i) {
            auto f = square(10.f + i * 8, 0, 0, 8);
            if (i + 1 < tiles)
                f.neighbours[1] = i + 2;
            if (i > 0)
                f.neighbours[3] = i;
            s.faces.push_back(f);
        }
        s.faces.push_back(square(514, 100, 0, 8));
        assets::Connection lift{"lift", 42, 0, {{518, 0, 4}, {518, 100, 4}}};
        lift.buttons = {{43, {518, 0, 4}, 0, false}, {44, {518, 100, 4}, 1, false}};
        s.connections.push_back(lift);
        Planner p(s);
        auto r = p.route({4, 320, 4}, target(518, 100, 4));
        check(r.status == Status::ready && r.needs_check,
              "route can descend far below the goal before a distant horizontal detour and ascent");
        auto first_action = std::find_if(r.segments.begin(), r.segments.end(),
                                         [](auto e) { return e.action != Action::walk; });
        auto ascent = std::find_if(r.segments.begin(), r.segments.end(),
                                   [](auto e) { return e.action == Action::lift; });
        check(first_action != r.segments.end() && first_action->action == Action::drop &&
                  first_action->a.y - first_action->b.y > 300 && ascent != r.segments.end() &&
                  ascent > first_action && ascent->b.y - ascent->a.y > 99,
              "long descent precedes the lift ascent instead of fabricating an upward jump");
        float walking = 0;
        for (auto e : r.segments)
            if (e.action == Action::walk)
                walking += std::hypot(e.b.x - e.a.x, e.b.z - e.a.z);
        check(walking > 450, "route retains the distant connected corridor between descent and ascent");

        auto barriers = std::make_shared<traversal::Surfaces>(
            traversal::Surfaces{{}, 1000, 500, {}, auto_camera::Terrain({})});
        // This separates the initial platform from all landings, but does not
        // cross either the far lift or the corridor that follows the landing.
        barriers->walls.push_back({9, -100, 9, 100, -10, 400, 1, 1});
        s.surfaces = barriers;
        Planner blocked(s);
        auto denied = blocked.route({4, 320, 4}, target(518, 100, 4));
        check(denied.status == Status::no_route && denied.segments.empty(),
              "a distant detour cannot bypass the air wall blocking its required initial descent");
    }
    {
        auto s = scene();
        s.faces = {square(0, 320, 0, 8), square(38, 0, 0, 8)};
        Planner p(s);
        auto r = p.route({4, 320, 4}, target(42, 0, 4));
        check(r.status == Status::ready && r.needs_check,
              "long fall includes horizontal reach beyond the initial eight metre scan");
        check(std::any_of(r.segments.begin(), r.segments.end(),
                          [](auto e) {
                              return e.action == Action::drop && e.a.y - e.b.y > 300 && e.sprint &&
                                     std::hypot(e.b.x - e.a.x, e.b.z - e.a.z) > 30;
                          }),
              "long horizontal fall records its downward direction and required sprint");

        s.faces[1] = square(80, 0, 0, 8);
        Planner too_far(s);
        auto denied = too_far.route({4, 320, 4}, target(84, 0, 4));
        check(denied.status == Status::no_route && denied.segments.empty(),
              "expanding search does not permit a fall beyond the horizontal movement envelope");
    }
    {
        auto s = scene();
        s.faces = {square(40, 0, 0, 8), square(0, 320, 0, 8), square(10, 0, 0, 8)};
        Planner missing_approach(s);
        auto partial = missing_approach.route({44, 0, 4}, target(14, 0, 4));
        check(partial.status == Status::approach_only && partial.approach_face >= 0 &&
                  !partial.segments.empty() && partial.segments.front().a.y > 300,
              "unreachable upper approach shows only its final leg, never a false complete route");
        assets::Connection lift{"lift", 42, 0, {{44, 0, 4}, {4, 320, 4}}};
        lift.buttons = {{43, {44, 0, 4}, 0, false}, {44, {4, 320, 4}, 1, false}};
        s.connections.push_back(lift);
        Planner p(s);
        auto r = p.route({44, 0, 4}, target(14, 0, 4));
        check(r.status == Status::ready, "reverse search finds an upper approach reachable by lift");
        check(std::any_of(r.segments.begin(), r.segments.end(),
                          [](auto e) { return e.action == Action::lift; }) &&
                  std::any_of(r.segments.begin(), r.segments.end(),
                              [](auto e) { return e.action == Action::drop; }),
              "route ascends before descending toward target");
    }
    {
        auto s = scene();
        s.faces = {square(0, 320, 0, 8), square(10, 0, 0, 8)};
        // More than one work batch of goal-connected faces are close to the
        // player in 3D but above normal jump height. The useful landing is much
        // lower and must still be examined after the first 64-face batch yields.
        constexpr int width = 8, rows = 9, first = 2;
        for (int z = 0; z < rows; ++z)
            for (int x = 0; x < width; ++x) {
                auto f = square(x * 4.f, 325, z * 4.f);
                int index = first + z * width + x;
                if (z > 0)
                    f.neighbours[0] = index - width;
                if (x + 1 < width)
                    f.neighbours[1] = index + 1;
                if (z + 1 < rows)
                    f.neighbours[2] = index + width;
                if (x > 0)
                    f.neighbours[3] = index - 1;
                s.faces.push_back(f);
            }
        assets::Connection lift{"lift", 42, 0, {{2, 325, 2}, {14, 0, 4}}};
        lift.buttons = {{43, {2, 325, 2}, 0, false}, {44, {14, 0, 4}, 1, false}};
        s.connections.push_back(lift);
        Planner p(s);
        auto r = p.route({4, 320, 4}, target(14, 0, 4));
        check(r.status == Status::ready &&
                  std::any_of(r.segments.begin(), r.segments.end(),
                              [](auto e) { return e.action == Action::drop && e.a.y - e.b.y > 300; }),
              "upper work batches retain the distant lower landing beyond the initial 64 faces");
        check(p.debug_stats().at("air_pairs").get<std::uint64_t>() > 0,
              "ordinary air expansion receives a turn before the remaining upper work resumes");
        Options serial_options;serial_options.gpu=false;serial_options.candidate_threads=1;
        Options parallel_options=serial_options;parallel_options.candidate_threads=8;
        Planner serial(s,{},serial_options),parallel(s,{},parallel_options);
        const auto sr=serial.route({4,320,4},target(14,0,4));
        const auto pr=parallel.route({4,320,4},target(14,0,4));
        check(sr.status==pr.status && sr.distance==pr.distance && sr.segments.size()==pr.segments.size() &&
              serial.edge_count()==parallel.edge_count(),"Parallel candidate filtering changed route or graph");
        for(size_t i=0;i<sr.segments.size();++i) {
            const auto &a=sr.segments[i],&b=pr.segments[i];
            check(a.action==b.action && a.a.x==b.a.x && a.a.y==b.a.y && a.a.z==b.a.z &&
                  a.b.x==b.b.x && a.b.y==b.b.y && a.b.z==b.b.z,
                  "Parallel candidate filtering changed ordered route segments");
        }
    }
    {
        auto s = scene();
        s.faces = {square(0, 0, 0), square(4, 0, 0)};
        s.faces[0].neighbours[1] = 1;
        s.faces[1].neighbours[3] = 0;
        Planner p(s);
        auto r = p.route({1, 0, 1}, target(7, 0, 2));
        check(r.status == Status::ready && r.distance > 5, "shared portal walking");
        auto t = target(7, 0, 2);
        t.status = TrackingStatus::none;
        check(p.route({1, 0, 1}, t).segments.empty(), "cancel clears route");
        t.status = TrackingStatus::unavailable;
        check(p.route({1, 0, 1}, t).status == Status::unavailable, "unknown is not cancelled");
        t = target(7, 0, 2);
        std::strcpy(t.scene, "elsewhere");
        check(p.route({1, 0, 1}, t).status == Status::other_scene, "cross-scene target");
        check(p.route({1, 5, 1}, target(7, 0, 2)).status == Status::airborne,
              "airborne does not snap to lower level");
    }
    {
        auto s = scene();
        s.faces = {square(0, 10, 0), square(0, 30, 0)};
        s.floors = {box(100, 1, 10), box(200, 2, 30)};
        Planner p(s);
        auto t = target(2, 0, 2, true, 200);
        auto r = p.route({1, 30, 1}, t);
        check(r.selected == 1 && r.destination.y == 30, "zero-height custom uses its target floor");
        check(select_layer(r, -1) == 0, "Alt minus selects the preceding surface");
        check(p.route({1, 10, 1}, t, 0).destination.y == 10, "manual lower physical surface");
        t.tier = 999;
        r = p.route({1, 30, 1}, t);
        check(r.status == Status::choose_floor && r.segments.empty(), "wrong tier requires manual selection");
        check(p.route({1, 10, 1}, t, 0).destination.y == 10, "manual confirm first candidate");
        r.target.tier_index = 2;
        check(select_layer(r, 1) == 1 && select_layer(r, -1) == 0,
              "missing floor switches around recorded tier");
        r = p.route({1, 30, 1}, t, 1);
        check(select_layer(r, -1) == 0 && select_layer(r, 1) == 1,
              "manual up-down does not return to ambiguous auto");
        check(p.route({1, 30, 1}, target(2, 30, 2, true)).destination.y == 30,
              "nonzero custom height preserved");
    }
    {
        auto s = scene();
        s.faces = {square(0, 0, 0), square(30, 15, 0)};
        s.connections.push_back({"jump", 42, 0, {{2, 0, 2}, {32, 15, 2}}});
        Planner p(s);
        auto r = p.route({1, 0, 1}, target(33, 15, 2));
        check(r.status == Status::ready && r.needs_check, "authored jump included as conditional");
        check(p.route({33, 15, 2}, target(1, 0, 1)).status == Status::no_route,
              "authored jump remains one-way");
    }
    {
        auto s = scene();
        s.faces = {square(0, 0, 0), square(30, 15, 0)};
        s.connections.push_back({"control", 42, 0, {{2, 0, 2}, {32, 15, 2}}});
        Planner p(s);
        check(p.route({1, 0, 1}, target(33, 15, 2)).status == Status::no_route,
              "switch wires are not walking routes");
    }
    {
        auto s = scene();
        s.faces = {square(0, 0, 0), square(4, .2f, 0)};
        s.faces[0].neighbours[1] = -2;
        s.faces[1].neighbours[3] = -6;
        Planner p(s);
        auto r = p.route({1, 0, 2}, target(7, .2f, 2));
        check(r.status == Status::ready && !r.needs_check, "matching external tile portals");
        s.faces[1].neighbours[3] = -2;
        Planner blocked(s);
        // Same-facing tile boundaries must not become an ordinary walking edge.
        r = blocked.route({1, 0, 2}, target(7, .2f, 2));
        check(r.status != Status::ready || r.needs_check, "reject same-facing portals");
    }
    {
        auto s = scene();
        s.faces = {square(0, 8, 0), square(5, 0, 0)};
        Planner p(s);
        auto r = p.route({2, 8, 2}, target(7, 0, 2));
        if (r.status != Status::ready || !r.needs_check)
            std::cerr << "drop edges=" << p.edge_count() << " status=" << int(r.status)
                      << " check=" << r.needs_check << '\n';
        check(r.status == Status::ready && r.needs_check, "downward traversal candidate");
        check(p.route({7, 0, 2}, target(2, 8, 2)).status == Status::no_route, "no reverse high jump");
        check(std::any_of(r.segments.begin(), r.segments.end(),
                          [](auto e) { return e.action == Action::drop && e.b.y < e.a.y; }),
              "drop direction recorded");
        check(p.route({7, 0, 2}, target(7, 0, 2)).status == Status::arrived,
              "landing on another level replans from the new position");
    }
    {
        auto s = scene();
        s.faces = {square(0, 0, 0), square(5, 0, 0)};
        auto surfaces = std::make_shared<traversal::Surfaces>(
            traversal::Surfaces{{}, 100, 100, {}, auto_camera::Terrain({})});
        surfaces->walls.push_back({4.5f, -10, 4.5f, 10, -5, 20, 1, 1});
        s.surfaces = surfaces;
        Planner p(s);
        check(p.route({2, 0, 2}, target(7, 0, 2)).status == Status::no_route,
              "known active air wall blocks jumping");
    }
    {
        auto s = std::make_shared<Scene>(scene());
        s->faces = {square(0, 0, 0)};
        Worker w;
        SampleState sample;
        sample.valid = 1;
        sample.generation = 1;
        sample.target = target(3, 0, 2);
        sample.received_ms = 1;
        sample.x = 1;
        sample.z = 1;
        std::shared_ptr<const Route> r;
        for (int i = 0; i < 100 && !r; ++i) {
            r = w.submit(s, sample, 0);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        check(r && r->status == Status::ready, "background live input integration");
        w.cancel_current();
        auto progress = w.progress_channel()->latest.load();
        check(progress && progress->cancelled && !progress->active, "manual cancel publishes terminal state");
        for (int i = 0; i < 5; i++) {
            ++sample.received_ms;
            sample.x += .01f;
            check(!w.submit(s, sample, 0), "movement must not restart a manually cancelled plan");
        }
        check(w.progress_channel()->latest.load()->cancelled, "cancel remains sticky on position updates");
        sample.target.x = 2;
        ++sample.received_ms;
        r.reset();
        for (int i = 0; i < 100 && !r; i++) {
            r = w.submit(s, sample, 0);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        check(r && r->status == Status::ready, "new tracking target resumes planning after cancel");
        sample.target.status = TrackingStatus::none;
        ++sample.received_ms;
        check(!w.submit(s, sample, 0), "cancel rejects old worker result synchronously");
        w.reset();
    }
    {
        SampleState s;
        s.valid = 1;
        s.target = target(1, 0, 1);
        check(valid_sample(s), "fixed snapshot accepted");
        s.target.x = INFINITY;
        check(!valid_sample(s), "invalid target rejected");
    }
}
} // namespace
int main() {
    try {
        tests();
        dynamic_step_tests();
        static_ground_walk_tests();
        std::cout << "Navigation tests passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
