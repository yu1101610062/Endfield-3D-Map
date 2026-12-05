#include "follow.hpp"
#include "worker.hpp"
#include "test_progress_gate.hpp"
#include "scene_epoch.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
using namespace endfield_map;
using namespace endfield_map::navigation;
namespace {
void check(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}
Route path(std::initializer_list<Segment> segments) {
    Route r;
    r.status = Status::ready;
    r.segments = segments;
    r.origin = r.segments.front().a;
    r.destination = r.segments.back().b;
    for (const auto &s : r.segments)
        r.distance += std::hypot(s.b.x - s.a.x, s.b.y - s.a.y, s.b.z - s.a.z);
    return r;
}
void geometry_tests() {
    SceneEpoch scene;
    check(scene.observe("") == 0, "unknown scene must not create a map epoch");
    check(scene.observe("dam/map") == 1, "first scene epoch");
    check(scene.observe("") == 1 && scene.observe("dam/map") == 1, "temporary absence retains scene epoch");
    check(scene.observe("dam/map") == 1, "same-map actor replacement retains scene epoch");
    check(scene.observe("other/map") == 2 && scene.observe("dam/map") == 3,
          "real scene changes invalidate resources");

    auto r = path({{{0, 0, 0}, {20, 0, 0}}, {{20, 0, 0}, {40, 0, 0}}});
    auto f = follow_route(r, {15, .15f, .5f});
    check(f && f->segments.size() == 2 && std::abs(f->distance - 25) < .01f,
          "15m travel trims walking corridor");
    check(!follow_route(r, {15, 3, 0}), "parallel wrong floor does not match walking corridor");
    check(!follow_route(r, {15, 0, 6}), "horizontal deviation requires replan");
    check(follow_route(r, {40, 3, 0}) == nullptr, "same XZ on another floor is not arrival");
    f = follow_route(r, {39.5f, 0, 0});
    check(f && f->status == Status::arrived && f->segments.empty(), "3D arrival clears completed segments");

    r = path({{{0, 0, 0}, {.5f, 0, 0}}, {{.5f, 0, 0}, {6, 0, 0}, Action::jump}, {{6, 0, 0}, {20, 0, 0}}});
    f = follow_route(r, {3, 2.5f, 0});
    check(f && f->segments.front().action == Action::jump,
          "ordinary jump apex preserves upcoming transition");
    f = follow_route(*f, {8, 0, 0});
    check(f && f->segments.front().action == Action::walk && f->distance < 13, "landing advances past jump");
    r = path({{{0, 0, 0}, {20, 0, 0}}, {{20, 0, 0}, {26, 0, 0}, Action::jump}, {{26, 0, 0}, {40, 0, 0}}});
    check(!follow_route(r, {23, 2.5f, 0}), "relaxed arc cannot skip a distant transition");

    r = path({{{0, 0, 0}, {0, 300, 0}, Action::lift}, {{0, 300, 0}, {10, 300, 0}}});
    f = follow_route(r, {.5f, 150, .5f});
    check(f && f->segments.front().action == Action::lift, "hundreds of metres on elevator keep route");
    r = path({{{0, 400, 0}, {5, 10, 0}, Action::drop}, {{5, 10, 0}, {20, 10, 0}}});
    f = follow_route(r, {4.5f, 220, 0});
    check(f && f->segments.front().action == Action::drop, "nonlinear long drop keeps destination corridor");
    check(!follow_route(r, {4.5f, 220, 8}), "drop envelope does not accept lateral departure");
}
std::shared_ptr<Scene> flat_scene() {
    auto s = std::make_shared<Scene>();
    s->id = "follow";
    s->generation = 1;
    assets::NavigationFace f;
    f.count = 4;
    f.points = {Point{0, 0, 0}, Point{40, 0, 0}, Point{40, 0, 40}, Point{0, 0, 40}};
    s->faces = {f};
    return s;
}
SampleState sample_at(float x, float z) {
    SampleState s;
    s.valid = 1;
    s.generation = 1;
    s.received_ms = 1000;
    s.x = x;
    s.z = z;
    s.target.status = TrackingStatus::tracked;
    s.target.x = 35;
    s.target.z = 2;
    std::strcpy(s.target.scene, "follow");
    std::strcpy(s.target.key, "target");
    return s;
}
std::shared_ptr<const Route> wait_ready(Worker &w, std::shared_ptr<const Scene> scene, SampleState &s,
                                      std::shared_ptr<const mechanisms::Snapshot> state = {}) {
    for (int i = 0; i < 400; ++i) {
        s.received_ms += 10;
        auto r = w.submit(scene, s, -1, state);
        if (r && r->status == Status::ready && !r->updating)
            return r;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    throw std::runtime_error("worker did not publish ready route");
}
void worker_tests() {
    auto scene = flat_scene();
    auto s = sample_at(1, 2);
    Worker worker;
    auto r = wait_ready(worker, scene, s);
    auto p = worker.progress_channel()->latest.load();
    check(p && p->queries == 1, "initial plan queried once");
    // No submissions while a menu/focus hides the UI. Resume after a long gap,
    // far beyond the old 5m-from-start and 1200ms-expiry limits.
    s.received_ms += 30000;
    s.x = 16;
    r = worker.submit(scene, s, -1);
    check(r && !r->updating && r->distance < 20, "resume follows remaining route without expiry");
    for (int i = 0; i < 12; ++i) {
        s.x += .5f;
        s.received_ms += 50;
        r = worker.submit(scene, s, -1);
        check(r && !r->updating, "normal travel never hides route");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    check(worker.progress_channel()->latest.load()->queries == 1,
          "following must not schedule fresh pathfinding");
    s.z = 9;
    s.received_ms += 10;
    r = worker.submit(scene, s, -1);
    check(r && r->updating && !r->segments.empty(), "deviation retains marked reference corridor");
    s.received_ms += 400;
    r = worker.submit(scene, s, -1);
    check(r && r->updating && worker.progress_channel()->latest.load()->queries == 1,
          "short deviation is debounced");
    s.received_ms += 300;
    r = wait_ready(worker, scene, s);
    check(worker.progress_channel()->latest.load()->queries == 2,
          "persistent deviation triggers exactly one replan");
    check(std::abs(r->origin.z - 9) < .01f, "new route begins at latest player position");
    worker.cancel_current();
    s.x += 1;
    s.received_ms += 10000;
    check(!worker.submit(scene, s, -1), "manual cancel stays cancelled during movement");
    s.target.x = 32;
    s.received_ms += 10;
    check(bool(wait_ready(worker, scene, s)), "new target resumes after cancellation");
}
void missing_support_tests() {
    for (bool with_state : {false,true}) {
        auto scene=flat_scene();
        auto s=sample_at(1,2);
        std::shared_ptr<mechanisms::Snapshot> state;
        if(with_state) {
            state=std::make_shared<mechanisms::Snapshot>();
            state->scene=scene->id;
            state->generation=s.generation;
            state->revision=1;
        }
        Options options;
        options.gpu=false;
        Worker worker(options);
        auto r=wait_ready(worker,scene,s,state);
        const auto destination=r->destination;
        // A moving carrier can be well away from the authored button/stop
        // coordinates. No static polygon exists below its current position.
        s.y=20;
        s.z=12;
        ++s.received_ms;
        worker.submit(scene,s,-1,state);
        s.received_ms+=601;
        for(int i=0;i<400;++i) {
            ++s.received_ms;
            r=worker.submit(scene,s,-1,state);
            if(r && r->support_pending) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        check(r && r->status==Status::ready && r->updating && r->support_pending && !r->segments.empty(),
              "missing static support must retain a marked reference corridor");
        check(r->destination.x==destination.x && r->destination.z==destination.z,
              "missing support must retain the original destination");
        const auto queries=worker.progress_channel()->history.load()->size();
        check(queries==2,"missing support is detected by one off-route query");
        for(int i=0;i<40;++i) {
            s.received_ms+=20;
            s.y+=.1f;
            if(state) {
                state=std::make_shared<mechanisms::Snapshot>(*state);
                ++state->revision; // unrelated device polling must not defeat the cooldown
            }
            r=worker.submit(scene,s,-1,state);
            check(r && r->support_pending && !r->segments.empty(),"carrier motion must keep reference visible");
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        check(worker.progress_channel()->history.load()->size()==queries,
              "support retry must be throttled despite movement and state polling");
        s.x=16;
        s.y=0;
        s.z=2;
        ++s.received_ms;
        r=worker.submit(scene,s,-1,state);
        check(r && !r->updating && !r->support_pending && r->distance<20,
              "landing on the corridor resumes following immediately");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        check(worker.progress_channel()->history.load()->size()==queries,
              "landing on the corridor must not start another global search");
    }
}
void queued_change_test() {
    auto large = flat_scene();
    large->faces.clear();
    for (int z = 0; z < 30; ++z)
        for (int x = 0; x < 30; ++x) {
            assets::NavigationFace f;
            f.count = 4;
            float a = x * 5.f, b = z * 5.f, y = ((x + z) % 7) * 5.f;
            f.points = {Point{a, y, b}, Point{a + 4, y, b}, Point{a + 4, y, b + 4}, Point{a, y, b + 4}};
            large->faces.push_back(f);
        }
    test::ProgressGate gate;
    Options options;
    options.gpu = false;
    Worker worker(options, [&](const Progress &p) { gate.observe(p); });
    test::ProgressGate::Guard release{gate};
    auto s = sample_at(1, 1);
    s.target.x = 146;
    s.target.y = 10;
    s.target.z = 146;
    worker.submit(large, s, -1);
    check(gate.wait(), "large query enters background planning");
    auto small = flat_scene();
    s.target.x = 35;
    s.target.y = 0;
    s.target.z = 2;
    ++s.received_ms;
    worker.submit(small, s, -1);
    // These arriving samples must not erase the replacement queued while the
    // old query is unwinding cancellation.
    for (int i = 0; i < 100; ++i) {
        ++s.received_ms;
        worker.submit(small, s, -1);
    }
    gate.release();
    auto r = wait_ready(worker, small, s);
    check(r->target.x == 35 && r->target.z == 2, "queued replacement survives frequent position samples");
}
Point point(const assets::Json &v) {
    return {v.at(0).get<float>(), v.at(1).get<float>(), v.at(2).get<float>()};
}
void replay(const char *file) {
    std::ifstream stream(file);
    auto json = assets::Json::parse(stream);
    Route original;
    original.status = Status::ready;
    original.destination = point(json.at("destination"));
    for (const auto &value : json.at("segments")) {
        Segment s;
        s.a = point(value.at("a"));
        s.b = point(value.at("b"));
        bool found = false;
        for (int i = 0; i <= int(Action::bridge); ++i)
            if (value.at("action") == action_name(Action(i))) {
                s.action = Action(i);
                found = true;
                break;
            }
        check(found, "unknown action in recorded route");
        original.segments.push_back(s);
    }
    original.origin = original.segments.front().a;
    auto current = std::make_shared<Route>(original);
    auto begin = std::chrono::steady_clock::now();
    size_t samples = 0;
    for (const auto &s : original.segments) {
        for (float t : {.25f, .5f, .75f, 1.f}) {
            Point p{s.a.x + t * (s.b.x - s.a.x), s.a.y + t * (s.b.y - s.a.y), s.a.z + t * (s.b.z - s.a.z)};
            if (s.action == Action::walk)
                p.y += .1f;
            auto next = follow_route(*current, p);
            if (!next)
                throw std::runtime_error("recorded route lost at sample " + std::to_string(samples));
            current = std::move(next);
            ++samples;
        }
    }
    check(current->status == Status::arrived, "recorded route reaches destination");
    auto live = follow_route(original, {-1784.29785f, 287.35425f, -1860.77332f});
    check(live && !live->updating && live->segments.size() < original.segments.size(),
          "observed incident position follows original old-dam route");
    auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    std::cout << "Replay " << original.segments.size() << " segments / " << samples << " samples, " << ms
              << " ms, arrival preserved\n";
}
} // namespace
int main(int argc, char **argv) {
    try {
        geometry_tests();
        worker_tests();
        missing_support_tests();
        queued_change_test();
        if (argc > 1)
            replay(argv[1]);
        std::cout << "Navigation following tests passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
