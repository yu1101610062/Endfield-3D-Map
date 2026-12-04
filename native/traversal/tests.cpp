#include "detector.hpp"
#include "assets/collision.hpp"
#include <iostream>
#include <stdexcept>
#include <fstream>
#include <cstring>
using namespace endfield_map;
using namespace traversal;
namespace {
void cache_tests() {
    auto check = [](bool ok, const char *message) {
        if (!ok)
            throw std::runtime_error(message);
    };
    struct Header {
        char magic[8], scene[64];
        std::uint32_t version;
        Point center;
        float radius, half_height;
        std::uint32_t boxes, triangles;
    } h{};
    static_assert(sizeof(h) == 104);
    std::memcpy(h.magic, "EFWALK04", 8);
    std::strcpy(h.scene, "test");
    h.version = 7;
    h.radius = h.half_height = 20;
    h.triangles = 1;
    std::vector<char> bytes;
    auto append = [&](const auto &v) {
        auto p = reinterpret_cast<const char *>(&v);
        bytes.insert(bytes.end(), p, p + sizeof(v));
    };
    append(h);
    for (Point p : {Point{0, 0, 0}, Point{2, 0, 0}, Point{0, 0, 2}})
        append(p);
    const auto support_end = bytes.size();
    append(std::uint32_t{0}); // caps
    append(std::uint32_t{0}); // air walls
    append(Point{});
    append(20.f);
    append(20.f);
    append(std::uint32_t{1});
    for (Point p : {Point{1, 0, -2}, Point{1, 4, -2}, Point{1, 0, 2}})
        append(p);
    auto path = std::filesystem::temp_directory_path() / "endfield-traversal-cache-test.bin";
    struct Cleanup {
        std::filesystem::path p;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove(p, ec);
        }
    } cleanup{path};
    auto write = [&](const auto &data) {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(data.data(), data.size());
        check(bool(out), "cache fixture write");
    };
    assets::Json meta = {{"scene_id", "test"}, {"resource_version", 7}};
    write(bytes);
    check(assets::collision_cache_matches(path,"test",7), "cache worker rejected complete file");
    auto loaded = load_window(path, meta);
    check(loaded && loaded->obstacles, "v4 retains obstacle mesh with no air-wall section");
    check(loaded->obstacles->terrain.intersects_segment({0, 1, 0}, {2, 1, 0}), "vertical solid retained");
    check(!load_window(path, {{"scene_id", "other"}, {"resource_version", 7}}),
          "wrong collision scene rejected");
    check(!load_window(path, {{"scene_id", "test"}, {"resource_version", 8}}),
          "wrong collision version rejected");
    // A collision-only map has no fabricated support surfaces.
    auto solids_only=bytes;
    solids_only.erase(solids_only.begin()+sizeof(h),solids_only.begin()+support_end);
    auto empty_support=h;empty_support.triangles=0;
    std::memcpy(solids_only.data(),&empty_support,sizeof(h));
    write(solids_only);
    loaded=load_window(path,meta);
    check(loaded && loaded->obstacles && loaded->caps.empty(), "collision-only cache rejected");
    auto broken = bytes;
    broken.pop_back();
    write(broken);
    check(!load_window(path, meta), "truncated collision mesh rejected");
    check(!assets::collision_cache_matches(path,"test",7), "cache worker accepted truncated file");
    broken = bytes;
    broken.push_back(0);
    write(broken);
    check(!load_window(path, meta), "trailing collision bytes rejected");
    broken = bytes;
    const std::uint32_t excessive = 32000001;
    std::memcpy(broken.data() + support_end + 8 + 20, &excessive, 4);
    write(broken);
    check(!load_window(path, meta), "excessive collision count rejected");
    // Scene-specific caches take priority and never leak geometry across maps.
    auto directory=path.parent_path()/"endfield-traversal-scene-test";
    auto named=directory/"traversal"/"7"/"test.bin";
    std::filesystem::create_directories(named.parent_path());
    auto save=[&](const auto &file,const auto &data) {
        std::ofstream out(file,std::ios::binary|std::ios::trunc);out.write(data.data(),data.size());
        check(bool(out),"scene cache fixture write");
    };
    save(directory/"traversal.bin",bytes);save(named,solids_only);
    check(load_scene(directory,meta)!=nullptr,"scene-specific collision cache not selected");
    check(!load_scene(directory,{{"scene_id","other"},{"resource_version",7}}),"cross-map fallback leaked collision");
    check(!load_scene(directory,{{"scene_id","test"},{"resource_version",8}}),"cross-version collision accepted");
    check(!load_scene(directory,{{"scene_id","../test"},{"resource_version",7}}),"scene path escaped cache directory");
    save(named,std::vector<char>{});
    check(!load_scene(directory,meta),"invalid named cache silently fell back to older geometry");
    std::filesystem::remove(named);
    check(load_scene(directory,meta)!=nullptr,"legacy matching scene cache was lost");
    std::filesystem::remove(directory/"traversal.bin");
    std::filesystem::remove(named.parent_path());std::filesystem::remove(directory/"traversal");std::filesystem::remove(directory);
    assets::write_collision_cache(path,"test",7,{{1,0,-2},{1,4,-2},{1,0,2}},{{0,-1,0,1,0,4,9,2}});
    loaded=load_window(path,meta);
    check(loaded && loaded->obstacles && loaded->walls.size()==1 && loaded->walls[0].flags==2 &&
        loaded->obstacles->terrain.intersects_segment({0,1,0},{2,1,0}),"native exporter/loader collision round trip failed");
    auto legacy = bytes;
    legacy.resize(support_end);
    std::memcpy(legacy.data(), "EFWALK01", 8);
    write(legacy);
    loaded = load_window(path, meta);
    check(loaded && !loaded->obstacles, "legacy cache remains explicitly without solids");
}
} // namespace
int main() {
    cache_tests();
    auto check = [](bool ok, const char *message) {
        if (!ok)
            throw std::runtime_error(message);
    };
    Detector d;
    const Surfaces *window = nullptr;
    std::uint64_t t = 0;
    auto step = [&](float x, float h, int n = 1) {
        for (int i = 0; i < n; ++i)
            d.observe({42.f, 10 + h, 100 - x}, t += 100, window);
    };
    auto climb = [&] {
        step(0, 0, 4);
        step(1, 1);
        step(2, 2, 4);
        check(d.result().count == 2, "first landing");
        step(3, 3);
        step(4, 4, 4);
        check(d.result().count == 3, "upper landing");
    };
    climb();
    step(5, 3);
    step(6, 2);
    step(7, 0, 4);
    check(d.result().count == 4, "forward crossing");
    step(7, 0, 82);
    check(!d.result().count, "expired record");
    d.reset();
    climb();
    step(3, 3);
    step(2, 2);
    step(1, 0, 4);
    check(!d.result().count, "backtrack");
    d.reset();
    climb();
    t += 500;
    step(6, 0, 4);
    check(!d.result().count, "sample gap");
    d.reset();
    climb();
    step(60, 0, 4);
    check(!d.result().count, "teleport");
    d.reset();
    step(0, 0, 4);
    for (int i = 1; i <= 50; ++i)
        step(i * .2f, i * .1f);
    step(10, 5, 5);
    check(!d.result().count, "ramp");
    d.reset();
    step(0, 0, 4);
    step(1, 1);
    step(2, 2, 2);
    step(3, 1);
    step(4, 0, 4);
    check(!d.result().count, "normal jump");
    step(4, 1);
    step(4, 2, 5);
    check(!d.result().count, "lift");
    std::vector<assets::Vertex> verts;
    auto floor = [&](float y, float lo, float hi) {
        Point a{40, y, lo}, b{44, y, lo}, c{44, y, hi}, e{40, y, hi};
        for (auto p : {a, b, c, a, c, e})
            verts.push_back({p});
    };
    floor(10, 85, 105);
    floor(14, 95, 97);
    Surfaces scene{{42, 10, 100}, 20, 10, {{{40, 10, 95}, {44, 14, 97}}}, auto_camera::Terrain(verts)};
    window = &scene;
    d.reset();
    step(0, 0, 4);
    check(d.nearby() && !d.suggestion(), "box before first jump, no invented foothold");
    climb();
    check(d.result().contacts[1].support == Support::unmatched, "unknown foothold");
    check(d.result().contacts[2].support == Support::container, "box support");
    step(5, 3);
    step(6, 2);
    step(7, 0, 4);
    check(d.result().count == 4, "confirmed crossing");
    d.interrupt();
    step(7, 0, 3);
    check(!d.suggestion(), "no reverse hint");
    d.interrupt();
    step(0, 0, 3);
    check(d.suggestion() && d.suggestion()->contacts[1].position.y == 12, "learned approach");
    d.reset();
    step(0, 0, 3);
    check(!d.suggestion(), "forget on scene change");
    check(!scene.beyond_box({42, 12, 98}, {42, 14, 96}, {45, 10, 95.5f}), "side exit");
    check(scene.support({42, 10, 65}) == Support::unknown, "outside collision window");
    Point approach{42, 10, 100};
    check(!scene.candidate(approach), "no cap data");
    scene.caps = {{42, 11, 98}};
    check(!scene.candidate(approach), "cap too low for second jump");
    scene.caps.push_back({42, 12, 98});
    check(scene.support({42, 12, 98}) == Support::mushroom, "landed on predicted mushroom");
    Detector fresh;
    fresh.observe(approach, 0, &scene);
    check(fresh.assist() && fresh.assist()->cap.y == 12 && fresh.assist()->landing.y == 14 &&
              !fresh.suggestion() && !fresh.result().count,
          "unseen two-stage climb");
    check(!scene.candidate({42, 10, 93}), "box between player and cap");
    check(!scene.candidate({42, 9, 100}), "different floor");
    Movement m;
    check(m.falling_time(320) > 5 && m.falling_time(320) < 5.1f,
          "hundreds of metres falling respects the resource terminal speed");
    check(std::abs(m.fallen_distance(m.falling_time(320)) - 320) < .001f,
          "capped fall duration and trajectory agree");
    auto flat = m.plan({}, {5, 0, 0}, {});
    check(flat && flat->gait == Gait::sprint && flat->reach > 5.5f && flat->reach < 5.6f, "sprint reach");
    check(!m.plan({}, {5, 1.8f, 0}, {}), "uphill reduces sprint range");
    check(!m.plan({}, {1, 2.11f, 0}, {}), "height limit");
    check(!m.plan({}, {5.7f, 0, 0}, {}), "sprint limit");
    auto run = m.plan({}, {2.4f, 2, 0}, {});
    check(run && run->gait == Gait::run, "run before sprint");
    check(m.runup(Gait::sprint) > m.runup(Gait::run), "acceleration distance");
    std::array<AirWall, 1> barrier{{{2.5f, -1, 2.5f, 1, 3, 4, 1, 1}}};
    check(!m.plan({}, {5, 0, 0}, barrier), "head hits elevated wall");
    barrier[0].low = 4;
    check(bool(m.plan({}, {5, 0, 0}, barrier)), "wall above jump");
    barrier[0] = {2.5f, .3f, 2.5f, 1, 0, 4, 1, 1};
    check(!m.plan({}, {5, 0, 0}, barrier), "wall edge within radius");
    barrier[0].high = 1;
    check(bool(m.plan({}, {5, 0, 0}, barrier)), "jump clears low wall");
    scene.walls = {{41, 99, 43, 99, 10, 16, 1, 1}};
    check(!scene.candidate(approach), "first hop blocked");
    scene.walls = {{41, 97.2f, 43, 97.2f, 10, 16, 2, 1}};
    check(!scene.candidate(approach), "second hop blocked");
    scene.walls.front().flags = 3;
    auto uncertain = scene.candidate(approach);
    check(uncertain && uncertain->needs_check, "conditional wall is uncertain");
    fresh.interrupt();
    check(!fresh.assist(), "no stale cap");
    std::cout << "Traversal checks passed\n";
}
