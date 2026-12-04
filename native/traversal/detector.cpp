#include "detector.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>

namespace endfield_map::traversal {
namespace {
bool valid(Point p) {
    return std::abs(p.x) < 1e6f && std::abs(p.y) < 1e6f && std::abs(p.z) < 1e6f;
}
float distance_xz(Point a, Point b) {
    return std::hypot(a.x - b.x, a.z - b.z);
}
bool on_box(const Box &b, Point p) {
    return std::abs(b.high.y - p.y) < .24f && p.x >= b.low.x && p.x <= b.high.x && p.z >= b.low.z &&
           p.z <= b.high.z;
}
} // namespace

std::shared_ptr<const Surfaces> load_window(const std::filesystem::path &file, const assets::Json &meta) {
    // LE v1: magic, scene, resource version, window, box and triangle counts, bounds, triangle soup.
    struct Header {
        char magic[8], scene[64];
        std::uint32_t version;
        Point center;
        float radius, half_height;
        std::uint32_t boxes, triangles;
    } h{};
    static_assert(sizeof(Header) == 104 && sizeof(Box) == 24 && sizeof(Point) == 12);
    std::ifstream in(file, std::ios::binary);
    if (!in.read(reinterpret_cast<char *>(&h), sizeof(h)))
        return {};
    const std::string_view magic(h.magic, 8);
    if ((magic != "EFWALK01" && magic != "EFWALK02" && magic != "EFWALK03" && magic != "EFWALK04") ||
        h.scene[63] || !meta.contains("scene_id") || meta.at("scene_id") != h.scene ||
        !meta.contains("resource_version") || meta.at("resource_version") != h.version || !valid(h.center) ||
        !(h.radius > 0 && h.radius <= 2000 && h.half_height > 0 && h.half_height <= 2000) || h.boxes > 8192 ||
        (!h.triangles && magic != "EFWALK04") || h.triangles > 400000)
        return {};
    std::vector<Box> boxes(h.boxes);
    if (h.boxes && !in.read(reinterpret_cast<char *>(boxes.data()), sizeof(Box) * h.boxes))
        return {};
    for (const auto &b : boxes)
        if (!valid(b.low) || !valid(b.high) || b.low.x > b.high.x || b.low.y > b.high.y || b.low.z > b.high.z)
            return {};
    std::vector<Point> points(h.triangles * 3);
    if (!in.read(reinterpret_cast<char *>(points.data()), sizeof(Point) * points.size()))
        return {};
    std::vector<Point> caps;
    if (magic != "EFWALK01") {
        std::uint32_t n = 0;
        if (!in.read(reinterpret_cast<char *>(&n), sizeof(n)) || n > 8192)
            return {};
        caps.resize(n);
        if (n && !in.read(reinterpret_cast<char *>(caps.data()), sizeof(Point) * n))
            return {};
        for (auto p : caps)
            if (!valid(p) || distance_xz(h.center, p) > h.radius ||
                std::abs(h.center.y - p.y) > h.half_height)
                return {};
    }
    std::vector<AirWall> walls;
    if (magic == "EFWALK03" || magic == "EFWALK04") {
        static_assert(sizeof(AirWall) == 32);
        std::uint32_t n = 0;
        if (!in.read(reinterpret_cast<char *>(&n), sizeof(n)) || (magic == "EFWALK03" && !n) || n > 65536)
            return {};
        walls.resize(n);
        if (!in.read(reinterpret_cast<char *>(walls.data()), sizeof(AirWall) * n))
            return {};
        for (auto w : walls)
            if (!valid({w.x0, w.low, w.z0}) || !valid({w.x1, w.high, w.z1}) || w.low > w.high || w.flags > 3)
                return {};
    }
    std::shared_ptr<const Obstacles> obstacles;
    if (magic == "EFWALK04") {
        struct ObstacleHeader {
            Point center;
            float radius, half_height;
            std::uint32_t triangles;
        } o{};
        static_assert(sizeof(ObstacleHeader) == 24);
        if (!in.read(reinterpret_cast<char *>(&o), sizeof(o)) || !valid(o.center) ||
            !(o.radius > 0 && o.radius <= 2000 && o.half_height > 0 && o.half_height <= 2000) ||
            !o.triangles || o.triangles > 32000000)
            return {};
        // Reject a truncated payload before allocating its declared mesh.
        const auto begin = in.tellg();
        in.seekg(0, std::ios::end);
        if (in.tellg() - begin != std::streamoff(o.triangles) * 3 * sizeof(Point))
            return {};
        in.seekg(begin);
        std::vector<assets::Vertex> solids;
        solids.reserve(size_t(o.triangles) * 3);
        for (std::uint32_t i = 0; i < o.triangles * 3; ++i) {
            Point p;
            if (!in.read(reinterpret_cast<char *>(&p), sizeof(p)) || !valid(p))
                return {};
            solids.push_back({p, 0});
        }
        // The second input keeps vertical faces and does not build walk portals.
        obstacles =
            std::make_shared<Obstacles>(o.center, o.radius, o.half_height,
                                        auto_camera::Terrain(std::span<const assets::Vertex>{}, solids));
    }
    if (in.peek() != EOF)
        return {};
    std::vector<assets::Vertex> vertices;
    vertices.reserve(points.size());
    for (auto p : points) {
        if (!valid(p))
            return {};
        vertices.push_back({p, 0});
    }
    return std::make_shared<Surfaces>(h.center, h.radius, h.half_height, std::move(boxes),
                                      auto_camera::Terrain(vertices), std::move(caps), std::move(walls),
                                      Movement{}, std::move(obstacles));
}

std::shared_ptr<const Surfaces> load_scene(const std::filesystem::path &directory, const assets::Json &meta) {
    if (!meta.contains("scene_id") || !meta.at("scene_id").is_string() ||
        !meta.contains("resource_version") || !meta.at("resource_version").is_number_integer() ||
        meta.at("resource_version") < 0) return {};
    const auto scene = meta.at("scene_id").get<std::string>();
    if (scene.empty() || scene.size() >= 64 ||
        scene.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != scene.npos)
        return {};
    const auto version = meta.at("resource_version").get<std::uint64_t>();
    if (version > UINT32_MAX) return {};
    const auto path = directory / L"traversal" / std::to_string(version) / (scene + ".bin");
    // A present but invalid override must not silently restore older geometry.
    std::error_code error;
    if (std::filesystem::exists(path, error)) return load_window(path, meta);
    if (error) return {};
    return load_window(directory / L"traversal.bin", meta);
}

std::optional<Assist> Surfaces::candidate(Point feet) const {
    // Broad-phase reach estimates only. The dynamic object may be inactive in the current quest phase.
    const float rise = motion.height, inset = motion.body_radius + .15f;
    if (caps.empty() || support(feet) != Support::surface)
        return {};
    std::optional<Assist> best;
    float score = 100;
    for (Point cap : caps) {
        float first = distance_xz(feet, cap);
        if (cap.y - feet.y < .45f || cap.y - feet.y > rise)
            continue;
        auto jump1 = motion.plan(feet, cap, walls);
        if (!jump1 || terrain.below(cap, motion.body_height + .1f, .1f))
            continue;
        float lead = motion.runup(jump1->gait) / first;
        Point runup{feet.x + (feet.x - cap.x) * lead, feet.y, feet.z + (feet.z - cap.z) * lead};
        if (support(runup) != Support::surface)
            continue;
        for (const auto &box : containers) {
            if (box.high.y - feet.y <= rise || box.high.y - cap.y < .45f ||
                box.high.y - cap.y > rise + .25f || box.high.x - box.low.x < 2 * inset ||
                box.high.z - box.low.z < 2 * inset)
                continue;
            Point q{std::clamp(cap.x, box.low.x + inset, box.high.x - inset), box.high.y,
                    std::clamp(cap.z, box.low.z + inset, box.high.z - inset)};
            float second = distance_xz(cap, q);
            if (second < .6f || first + second >= score || distance_xz(feet, q) <= first ||
                support(q) != Support::container)
                continue;
            auto floor = terrain.below(q, .18f, .22f);
            if (!floor || terrain.below(floor.point, motion.body_height + .1f, -.15f))
                continue;
            auto jump2 = motion.plan(cap, floor.point, walls);
            if (!jump2)
                continue;
            bool check = walls.empty() || jump1->needs_check || jump2->needs_check;
            best = Assist{cap, floor.point, *jump1, *jump2, check};
            score = first + second;
        }
    }
    return best;
}

Support Surfaces::support(Point p) const {
    if (distance_xz(center, p) > radius - .4f || std::abs(p.y - center.y) > half_height - .4f)
        return Support::unknown;
    // A settled contact can corroborate the precomputed crown, even when the static mesh lacks it.
    for (Point cap : caps)
        if (distance_xz(cap, p) <= motion.body_radius && std::abs(cap.y - p.y) <= .18f)
            return Support::mushroom;
    // Require the center and at least three points of the foot print. A thin rim is insufficient.
    int hits = 0;
    for (auto d : {Point{}, Point{.3f, 0, 0}, Point{-.3f, 0, 0}, Point{0, 0, .3f}, Point{0, 0, -.3f}}) {
        auto hit = terrain.below(presentation::add(p, d), .18f, .22f);
        if (!hit && d.x == 0 && d.z == 0)
            return Support::unmatched;
        hits += bool(hit);
    }
    if (hits < 4)
        return Support::unmatched;
    for (const auto &b : containers)
        if (on_box(b, p))
            return Support::container;
    return Support::surface;
}

std::optional<Point> Surfaces::nearby_top(Point p) const {
    std::optional<Point> best;
    if (distance_xz(center, p) > radius || std::abs(p.y - center.y) > half_height)
        return best;
    float range = 12.f;
    for (const auto &b : containers) {
        Point q{(b.low.x + b.high.x) * .5f, b.high.y, (b.low.z + b.high.z) * .5f};
        float d = distance_xz(p, q);
        if (d < range && q.y - p.y > .8f && q.y - p.y < 6.f && support(q) == Support::container) {
            best = q;
            range = d;
        }
    }
    return best;
}

bool Surfaces::beyond_box(Point approach, Point upper, Point landing) const {
    for (const auto &b : containers) {
        if (!on_box(b, upper))
            continue;
        auto opposite = [](float a, float b, float lo, float hi) {
            return (a < lo && b > hi) || (a > hi && b < lo);
        };
        if (opposite(approach.x, landing.x, b.low.x, b.high.x) ||
            opposite(approach.z, landing.z, b.low.z, b.high.z))
            return true;
    }
    return false;
}

void Detector::interrupt() {
    recent.clear();
    base.reset();
    scan.reset();
    top.reset();
    pending.reset();
    path = {};
    max_rise_speed = 0;
}
void Detector::reset() {
    interrupt();
    observed.clear();
}

const Crossing *Detector::suggestion() const {
    if (recent.empty() || path.count)
        return nullptr;
    auto p = recent.back().p;
    const Crossing *best = nullptr;
    float nearest = 5.f;
    for (const auto &route : observed) {
        auto start = route.contacts[0].position, end = route.contacts[3].position;
        float d = distance_xz(p, start);
        if (std::abs(start.y - p.y) < .6f && d < nearest && d + 1.f < distance_xz(p, end)) {
            best = &route;
            nearest = d;
        }
    }
    return best;
}

void Detector::observe(Point p, std::uint64_t ms, const Surfaces *surfaces) {
    if (!valid(p)) {
        interrupt();
        return;
    }
    if (!recent.empty()) {
        auto last = recent.back();
        if (last.ms == ms)
            return;
        auto dt = ms - last.ms;
        if (ms < last.ms || dt > 300 || auto_camera::length(presentation::sub(p, last.p)) > 1.2f + .024f * dt)
            interrupt();
        else
            max_rise_speed = std::max(max_rise_speed, (p.y - last.p.y) * 1000.f / float(dt));
    }
    if (surfaces && (!scan || ms - scan->ms >= 200)) {
        scan = Sample{p, ms};
        top = surfaces->nearby_top(p);
        pending = surfaces->candidate(p);
    }
    if (!surfaces) {
        scan.reset();
        top.reset();
        pending.reset();
    }
    if (path.count) {
        const auto &last = path.contacts[path.count - 1];
        if (ms - last.detected_ms > (path.count == 4 ? 8000u : 5000u) ||
            distance_xz(last.position, p) > (path.count == 4 ? 25.f : 10.f))
            path = {};
    }
    recent.push_back({p, ms});
    while (recent.size() > 1 && ms - recent[1].ms >= 240)
        recent.pop_front();
    // A short flat approach can seed the ground, but never confirms an aerial contact.
    if (recent.size() < 2 || ms - recent.front().ms < (base ? 240u : 90u))
        return;
    float lo = p.y, hi = p.y;
    for (auto s : recent) {
        lo = std::min(lo, s.p.y);
        hi = std::max(hi, s.p.y);
    }
    if (hi - lo <= .13f && (!base || recent.size() >= 3))
        settle({p, ms}, surfaces);
}

void Detector::settle(Sample now, const Surfaces *surfaces) {
    auto from = base;
    base = now;
    float speed = max_rise_speed;
    max_rise_speed = 0;
    if (!from || path.count == 4)
        return;
    auto a = from->p, b = now.p;
    float dy = b.y - a.y, dxz = distance_xz(a, b);
    if (std::abs(dy) < .25f)
        return;
    auto contact = [&](Sample s) {
        return Contact{s.p, surfaces ? surfaces->support(s.p) : Support::unknown, s.ms};
    };
    bool jump =
        dy >= .8f && dy <= 3.2f && speed >= 3.f && dxz >= .6f && dxz <= 7.f && now.ms - from->ms <= 2000;
    if (jump) {
        if (path.count == 2 && distance_xz(path.contacts[1].position, a) < 3.f) {
            path.contacts[2] = contact(now);
            path.count = 3;
        } else {
            path.contacts[0] = contact(*from);
            path.contacts[1] = contact(now);
            path.count = 2;
        }
        return;
    }
    if (path.count == 3 && dy <= -1.5f && dxz <= 12.f && now.ms - from->ms <= 2500) {
        auto mid = path.contacts[1].position, high = path.contacts[2].position;
        float along = (high.x - mid.x) * (b.x - high.x) + (high.z - mid.z) * (b.z - high.z);
        bool box = path.contacts[2].support == Support::container;
        if (along > distance_xz(mid, high) && (!box || (surfaces && surfaces->beyond_box(mid, high, b)))) {
            path.contacts[3] = contact(now);
            path.count = 4;
            // Reuse only an observed direction with confirmed ground and container geometry.
            if (box && path.contacts[0].support == Support::surface &&
                path.contacts[3].support == Support::surface) {
                std::erase_if(observed, [&](const Crossing &old) {
                    return auto_camera::length(presentation::sub(old.contacts[1].position, mid)) < 1 &&
                           auto_camera::length(presentation::sub(old.contacts[3].position, b)) < 2;
                });
                if (observed.size() >= 32)
                    observed.erase(observed.begin());
                observed.push_back(path);
            }
            return;
        }
    }
    path = {};
}
} // namespace endfield_map::traversal
