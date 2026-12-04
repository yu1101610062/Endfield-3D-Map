#include "planner.hpp"
#include "gpu_collision.hpp"
#include "presentation/view.hpp"
#include <queue>
#include <set>
#include <numeric>
#include <unordered_map>
#include <numbers>
#include <bit>
#include <chrono>
namespace endfield_map::navigation {
namespace {
using presentation::add;
using presentation::dot;
using presentation::mul;
using presentation::sub;
float distance(Point a, Point b) {
    auto p = sub(a, b);
    return std::sqrt(dot(p, p));
}
float horizontal(Point a, Point b) {
    return std::hypot(a.x - b.x, a.z - b.z);
}
Point mix(Point a, Point b, float t) {
    return add(a, mul(sub(b, a), t));
}
bool finite(Point p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}
using Cell = std::pair<int, int>;
Cell cell(Point p, float size = 12) {
    return {int(std::floor(p.x / size)), int(std::floor(p.z / size))};
}
// Returns the closest horizontal point on a detail triangle, with barycentric height.
Point project(Point p, Point a, Point b, Point c) {
    float den = (b.z - c.z) * (a.x - c.x) + (c.x - b.x) * (a.z - c.z);
    if (std::abs(den) > 1e-8f) {
        float u = ((b.z - c.z) * (p.x - c.x) + (c.x - b.x) * (p.z - c.z)) / den;
        float v = ((c.z - a.z) * (p.x - c.x) + (a.x - c.x) * (p.z - c.z)) / den;
        if (u >= -1e-5f && v >= -1e-5f && u + v <= 1.00001f)
            return {p.x, u * a.y + v * b.y + (1 - u - v) * c.y, p.z};
    }
    Point best = a;
    float d = INFINITY;
    for (auto e : {std::pair{a, b}, std::pair{b, c}, std::pair{c, a}}) {
        auto v = sub(e.second, e.first);
        float n = v.x * v.x + v.z * v.z;
        float t = n > 0 ? std::clamp(((p.x - e.first.x) * v.x + (p.z - e.first.z) * v.z) / n, 0.f, 1.f) : 0;
        auto q = mix(e.first, e.second, t);
        float s = horizontal(p, q);
        if (s < d) {
            d = s;
            best = q;
        }
    }
    return best;
}
bool inside_shape(const assets::Json &s, Point p) {
    auto pos = s.at("position"), rot = s.at("rotation"), size = s.at("size");
    // Unsupported tilted volumes remain unknown rather than expanding to an AABB.
    if (std::abs(rot.value("x", 0.f)) > .001f || std::abs(rot.value("z", 0.f)) > .001f)
        return false;
    p = sub(p, {pos.at("x"), pos.at("y"), pos.at("z")});
    float a = rot.value("y", 0.f) * std::numbers::pi_v<float> / 180, cs = std::cos(a), sn = std::sin(a);
    p = {cs * p.x - sn * p.z, p.y, sn * p.x + cs * p.z};
    if (s.value("shapeType", -1) == 1)
        return std::abs(p.x) <= size.at("x").get<float>() * .5f &&
               std::abs(p.y) <= size.at("y").get<float>() * .5f &&
               std::abs(p.z) <= size.at("z").get<float>() * .5f;
    if (s.value("shapeType", -1) != 3 || p.y < 0 || p.y > size.at("y").get<float>())
        return false;
    const auto &points = s.at("polyLinePoints");
    bool hit = false;
    for (size_t i = 0, j = points.size() ? points.size() - 1 : 0; i < points.size(); j = i++) {
        float x = points[i].at("x"), z = points[i].at("y"), u = points[j].at("x"), v = points[j].at("y");
        if ((z > p.z) != (v > p.z) && p.x < (u - x) * (p.z - z) / (v - z) + x)
            hit = !hit;
    }
    return hit;
}
} // namespace
struct Planner::Impl {
    struct Edge {
        int from, to;
        Point a, b;
        Action action;
        bool check = false, sprint = false;
        std::uint64_t device = 0;
        float cost = 0;
        // 0 validated, 1 optimistic air candidate, 2 blocked. Pending edges
        // participate only in internal searches, never in a published route.
        unsigned validation = 0;
        std::array<int, 2> stops{-1, -1};
    };
    struct Node {
        assets::NavigationFace face;
        Point center;
        std::vector<unsigned> triangles;
        std::vector<int> out, in;
        bool auxiliary = false;
        int bridge = -1;
    };
    struct Bridge {
        int begin, end;
        Point snap_extent;
        std::uint64_t device;
    };
    struct Launch {
        int face;
        Point p;
    };
    struct Terminal {
        Candidate support;
        Endpoint kind = Endpoint::nearby;
        float cost = 0;
        int landing = -1;
        Point touchdown{}, contact{};
        float seconds = 0;
        bool sprint = false, visible = false, disabled = false;
    };
    static constexpr int target_set = -2;
    std::vector<Terminal> terminals;
    int terminal_selected = -1;
    Point airborne_target{};
    struct Statistics {
        const char *phase = "idle";
        std::uint64_t upper_pairs = 0, air_pairs = 0, descending_calls = 0, flight_calls = 0,
                      flight_steps = 0, runup_calls = 0, body_calls = 0, solid_broadphase_hits = 0,
                      deck_broadphase_hits = 0;
    };
    mutable Statistics stats;
    Options options;
    ProgressSink sink;
    mutable Progress progress;
    using Clock = std::chrono::steady_clock;
    Clock::time_point started = Clock::now();
    mutable Clock::time_point last_progress{};
    bool defer_validation = false, gpu_attempted = false;
    std::unique_ptr<GpuCollision> gpu;
    GpuCollisionStats gpu_query_start;
    mutable std::vector<CollisionRay> *collect_rays = nullptr;
    const Scene &scene;
    assets::Cancel cancel;
    std::vector<Node> nodes;
    std::vector<Bridge> bridges;
    std::vector<Edge> edges;
    std::map<Cell, std::vector<int>> cells;
    std::vector<float> distances;
    std::vector<int> next;
    int cached_goal = -1;
    bool air_built = false, air_prepared = false, bridge_air_built = false;
    std::map<Cell, std::vector<Launch>> launches;
    std::vector<Launch> air_launches;
    std::vector<size_t> air_order;
    size_t air_cursor = 0;
    std::vector<std::vector<Point>> boundary_points;
    std::vector<bool> upper_checked;
    int upper_goal = -1;
    std::vector<int> walk_component;
    std::vector<int> static_walk_component;
    int walk_group(int node) const {
        return mechanism_snapshot ? static_walk_component[node] : walk_component[node];
    }
    float highest = -INFINITY;
    traversal::Movement movement;
    std::unique_ptr<auto_camera::Terrain> decks;
    mutable std::map<std::array<std::uint32_t, 3>, bool> launch_clear_cache;
    std::shared_ptr<const mechanisms::Snapshot> mechanism_snapshot;
    std::map<std::uint64_t, mechanisms::DeviceState> mechanism_states;
    using Unlocks = std::vector<std::uint64_t>;
    bool mechanism_context = false;
    void set_mechanisms(std::shared_ptr<const mechanisms::Snapshot> value) {
        if (value && !mechanism_snapshot && air_prepared)
            for (auto &edge : edges)
                if ((edge.action == Action::jump || edge.action == Action::drop) && edge.validation == 0)
                    edge.validation = 1; // legacy support assumptions need strict revalidation
        mechanism_snapshot = std::move(value);
        mechanism_states.clear();
        mechanism_context = mechanism_snapshot && !mechanism_snapshot->stale && mechanism_snapshot->scene == scene.id &&
                            mechanism_snapshot->generation == scene.generation;
        if (mechanism_context)
            for (const auto &state : mechanism_snapshot->devices) {
                if (!state.id)
                    continue;
                // Conflicting duplicate observations never grant access.
                auto [it, fresh] = mechanism_states.emplace(state.id, state);
                if (!fresh && (it->second.availability != state.availability ||
                               it->second.permanent_unlock != state.permanent_unlock ||
                               it->second.available_stops != state.available_stops))
                    it->second.availability = mechanisms::Availability::unknown;
            }
        cached_goal = -1;
        upper_goal = -1;
    }
    bool device_open(std::uint64_t id, const Unlocks &unlocked) const {
        if (!id || !mechanism_snapshot)
            return true;
        auto it = mechanism_states.find(id);
        if (it == mechanism_states.end())
            return false;
        return it->second.availability == mechanisms::Availability::open ||
               (it->second.availability == mechanisms::Availability::closed &&
                it->second.permanent_unlock && std::binary_search(unlocked.begin(), unlocked.end(), id));
    }
    bool node_open(int node, const Unlocks &unlocked) const {
        return nodes[node].bridge < 0 || device_open(bridges[nodes[node].bridge].device, unlocked);
    }
    bool edge_open(const Edge &edge, const Unlocks &unlocked) const {
        if (mechanism_snapshot && edge.action == Action::lift) {
            const auto state = mechanism_states.find(edge.device);
            if (state == mechanism_states.end() || !mechanisms::stops_open(state->second, edge.stops))
                return false;
        }
        // A jump between two distinct dynamic decks requires BOTH decks, even
        // though its historical display device field names only one of them.
        return edge.validation != 2 && device_open(edge.device, unlocked) &&
               node_open(edge.from, unlocked) && node_open(edge.to, unlocked);
    }
    void publish(bool force = false) const {
        const auto now = Clock::now();
        if (!force && now - last_progress < std::chrono::milliseconds(100))
            return;
        last_progress = now;
        progress.elapsed_ms = std::chrono::duration<double, std::milli>(now - started).count();
        progress.phase = stats.phase;
        progress.pairs = stats.air_pairs + stats.upper_pairs;
        progress.launches_done = air_cursor;
        progress.launches_total = air_order.size();
        progress.edges = edges.size();
        if (gpu) {
            const auto &g = gpu->stats();
            progress.gpu_ms = g.gpu_ms - gpu_query_start.gpu_ms;
            progress.gpu_wait_ms = g.wait_ms - gpu_query_start.wait_ms;
            progress.gpu_batches = g.batches - gpu_query_start.batches;
            progress.rays = g.rays - gpu_query_start.rays;
        }
        if (sink)
            sink(progress);
    }
    void checkpoint() const {
        publish();
        assets::cancellation(cancel);
    }
    explicit Impl(const Scene &s, assets::Cancel c, Options o, ProgressSink callback)
        : options(o), sink(std::move(callback)), scene(s), cancel(std::move(c)) {
        progress.active = true;
        stats.phase = "index";
        publish(true);
        if (s.surfaces)
            movement = s.surfaces->motion;
        assets::require(s.triangles.size() == s.owners.size() * 3, "Navigation triangle ownership mismatch");
        nodes.reserve(s.faces.size());
        for (auto f : s.faces) {
            assets::require(f.count >= 3 && f.count <= 6 && f.area < 32, "Invalid navigation face");
            Point p{};
            for (unsigned i = 0; i < f.count; ++i) {
                assets::require(finite(f.points[i]), "Invalid navigation coordinate");
                p = add(p, f.points[i]);
                highest = std::max(highest, f.points[i].y);
            }
            nodes.push_back({f, mul(p, 1.f / f.count), {}, {}, {}});
        }
        for (unsigned i = 0; i < s.owners.size(); ++i) {
            assets::require(s.owners[i] < nodes.size(), "Invalid navigation owner");
            for (unsigned j = 0; j < 3; ++j) {
                assets::require(finite(s.triangles[i * 3 + j]), "Invalid navigation detail");
                highest = std::max(highest, s.triangles[i * 3 + j].y);
            }
            nodes[s.owners[i]].triangles.push_back(i);
        }
        if (s.surfaces) {
            auto foothold = [&](Point p, float half) {
                assets::NavigationFace f;
                f.count = 4;
                f.points = {Point{p.x - half, p.y, p.z - half}, Point{p.x + half, p.y, p.z - half},
                            Point{p.x + half, p.y, p.z + half}, Point{p.x - half, p.y, p.z + half}};
                nodes.push_back({f, p, {}, {}, {}, true});
                highest = std::max(highest, p.y);
            };
            for (auto p : s.surfaces->caps)
                foothold(p, .38f);
            for (auto b : s.surfaces->containers) {
                Point p = mul(add(b.low, b.high), .5f);
                p.y = b.high.y;
                foothold(p, std::min({1.f, (b.high.x - b.low.x) * .4f, (b.high.z - b.low.z) * .4f}));
            }
        }
        for (const auto &link : s.connections) {
            if (link.kind != "bridge" || link.deck.empty())
                continue;
            checkpoint();
            assets::require(finite(link.snap_extent) && link.snap_extent.x >= 0 && link.snap_extent.y >= 0 &&
                                link.snap_extent.z >= 0,
                            "Invalid bridge snap extent");
            int first = int(nodes.size()), index = int(bridges.size());
            for (auto f : link.deck) {
                assets::require(f.count >= 3 && f.count <= 6 && f.area < 32, "Invalid bridge face");
                Point center{};
                for (unsigned i = 0; i < f.count; ++i) {
                    assets::require(finite(f.points[i]), "Invalid bridge coordinate");
                    center = add(center, f.points[i]);
                    highest = std::max(highest, f.points[i].y);
                    if (f.neighbours[i] >= 0) {
                        assets::require(f.neighbours[i] < int(link.deck.size()), "Invalid bridge adjacency");
                        f.neighbours[i] += first;
                    }
                }
                nodes.push_back({f, mul(center, 1.f / f.count), {}, {}, {}, true, index});
            }
            bridges.push_back({first, int(nodes.size()), link.snap_extent, link.source});
        }
        for (int i = 0; i < int(nodes.size()); ++i) {
            if ((i & 1023) == 0)
                checkpoint();
            auto &n = nodes[i];
            if (n.face.area)
                continue;
            auto lo = n.face.points[0], hi = lo;
            for (unsigned j = 1; j < n.face.count; ++j) {
                auto p = n.face.points[j];
                lo.x = std::min(lo.x, p.x);
                lo.z = std::min(lo.z, p.z);
                hi.x = std::max(hi.x, p.x);
                hi.z = std::max(hi.z, p.z);
            }
            auto l = cell(lo), h = cell(hi);
            assets::require(h.first - l.first < 1000 && h.second - l.second < 1000,
                            "Navigation face too large");
            for (int x = l.first; x <= h.first; ++x)
                for (int z = l.second; z <= h.second; ++z)
                    cells[{x, z}].push_back(i);
            n.center = on_face(i, n.center);
        }
        std::vector<assets::Vertex> vertices;
        vertices.reserve(s.triangles.size());
        for (const auto &n : nodes) {
            // Conditional, possibly retracted bridges are route candidates, not
            // confirmed collision surfaces that can block other trajectories.
            if (n.bridge >= 0)
                continue;
            if (n.triangles.empty())
                for (unsigned k = 2; k < n.face.count; ++k)
                    for (auto p : {n.face.points[0], n.face.points[k - 1], n.face.points[k]})
                        vertices.push_back({p, 0});
            else
                for (auto t : n.triangles)
                    for (unsigned k = 0; k < 3; ++k)
                        vertices.push_back({s.triangles[t * 3 + k], 0});
        }
        decks = std::make_unique<auto_camera::Terrain>(vertices);
        checkpoint();
        build_walk();
        build_bridge_access();
        build_devices();
        progress.active = false;
        publish(true);
    }
    Point on_face(int i, Point p) const {
        auto &n = nodes[i];
        Point best = n.center;
        float d = INFINITY;
        auto test = [&](Point a, Point b, Point c) {
            auto q = project(p, a, b, c);
            auto v = horizontal(p, q);
            if (v < d) {
                d = v;
                best = q;
            }
        };
        if (n.triangles.empty())
            for (unsigned j = 2; j < n.face.count; ++j)
                test(n.face.points[0], n.face.points[j - 1], n.face.points[j]);
        else
            for (auto t : n.triangles)
                test(scene.triangles[t * 3], scene.triangles[t * 3 + 1], scene.triangles[t * 3 + 2]);
        return best;
    }
    std::vector<int> nearby(Point p, float radius) const {
        std::vector<int> out;
        auto l = cell({p.x - radius, 0, p.z - radius}), h = cell({p.x + radius, 0, p.z + radius});
        for (int x = l.first; x <= h.first; ++x)
            for (int z = l.second; z <= h.second; ++z)
                if (auto it = cells.find({x, z}); it != cells.end())
                    out.insert(out.end(), it->second.begin(), it->second.end());
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }
    Candidate snap(Point p, float radius, float up, float down, bool current_only = false) const {
        Candidate best;
        float score = INFINITY;
        for (int i : nearby(p, radius)) {
            if (current_only && !node_open(i, {}))
                continue;
            auto q = on_face(i, p);
            float dy = q.y - p.y, dx = horizontal(q, p), d = distance(q, p);
            if (dx > radius || dy > up || dy < -down || d >= score)
                continue;
            score = d;
            best.point = q;
            best.face = i;
        }
        return best;
    }
    // Finite segment vs expanded wall prism. Unknown conditional walls stay conditional.
    int wall(Point a, Point b) const {
        if (!scene.surfaces)
            return 0;
        int result = 0;
        for (auto &w : scene.surfaces->walls) {
            if (std::min(a.y, b.y) > w.high || std::max(a.y, b.y) + movement.body_height < w.low)
                continue;
            float ex = w.x1 - w.x0, ez = w.z1 - w.z0, len = std::hypot(ex, ez);
            if (len < .001f)
                continue;
            float u = ex / len, v = ez / len, r = movement.body_radius + .06f, lo = 0, hi = 1;
            auto clip = [&](float x, float d, float end) {
                if (std::abs(d) < 1e-6f)
                    return x >= -r && x <= end + r;
                float s = (-r - x) / d, t = (end + r - x) / d;
                lo = std::max(lo, std::min(s, t));
                hi = std::min(hi, std::max(s, t));
                return lo <= hi;
            };
            auto d = sub(b, a);
            float x = a.x - w.x0, z = a.z - w.z0;
            if (clip(x * u + z * v, d.x * u + d.z * v, len) && clip(z * u - x * v, d.z * u - d.x * v, 0)) {
                float y0 = a.y + d.y * lo, y1 = a.y + d.y * hi;
                if (std::min(y0, y1) > w.high || std::max(y0, y1) + movement.body_height < w.low)
                    continue;
                if (w.flags == 1)
                    return 2;
                result = 1;
            }
        }
        return result;
    }
    void edge(int u, int v, Point a, Point b, Action action, bool check = false, bool sprint = false,
              std::uint64_t device = 0, std::array<int, 2> stops = {-1, -1}) {
        if (u == v || nodes[u].face.area || nodes[v].face.area)
            return;
        int w = std::max(wall(nodes[u].center, a), wall(b, nodes[v].center));
        if (action == Action::walk || action == Action::bridge)
            w = std::max(w, wall(a, b));
        if (w == 2)
            return;
        if (!device) {
            int bridge = nodes[u].bridge >= 0 ? nodes[u].bridge : nodes[v].bridge;
            if (bridge >= 0)
                device = bridges[bridge].device;
        }
        float penalty = (action == Action::walk || action == Action::bridge) ? 0
                        : action == Action::jump                             ? 9
                        : action == Action::drop                             ? 25
                                                                             : 20;
        float cost = distance(nodes[u].center, a) + distance(a, b) + distance(b, nodes[v].center) + penalty;
        const bool pending =
            defer_validation && options.lazy_validation && (action == Action::jump || action == Action::drop);
        for (int id : nodes[u].out) {
            auto &e = edges[id];
            if (e.to != v || e.action != action || e.device != device || e.stops != stops)
                continue;
            if (e.validation == 0 && e.cost <= cost)
                return;
            // Preserve alternative take-off points until a cheaper connection
            // is actually validated. Remember rejected exact candidates too.
            if (pose_key(e.a) == pose_key(a) && pose_key(e.b) == pose_key(b) && e.sprint == sprint)
                return;
        }
        int id = int(edges.size());
        edges.push_back({u, v, a, b, action, check || w == 1 || nodes[u].auxiliary || nodes[v].auxiliary,
                         sprint, device, std::max(cost, .001f), pending ? 1u : 0u, stops});
        nodes[u].out.push_back(id);
        nodes[v].in.push_back(id);
    }
    void build_walk() {
        struct Portal {
            int node, side;
            Point a, b;
        };
        std::map<Cell, std::vector<Portal>> external;
        for (int i = 0; i < int(nodes.size()); ++i) {
            auto &f = nodes[i].face;
            if (f.area)
                continue;
            for (unsigned j = 0; j < f.count; ++j) {
                auto k = f.neighbours[j];
                auto a = f.points[j], b = f.points[(j + 1) % f.count];
                if (k >= 0) {
                    int limit = nodes[i].bridge >= 0 ? int(nodes.size()) : int(scene.faces.size());
                    assets::require(k < limit && nodes[k].bridge == nodes[i].bridge,
                                    "Invalid navigation adjacency");
                    auto &g = nodes[k].face;
                    if (std::find(g.neighbours.begin(), g.neighbours.begin() + g.count, i) ==
                        g.neighbours.begin() + g.count)
                        continue;
                    auto m = mix(a, b, .5f);
                    bool bridge = nodes[i].bridge >= 0;
                    edge(i, k, on_face(i, m), on_face(k, m), bridge ? Action::bridge : Action::walk, bridge,
                         false, bridge ? bridges[nodes[i].bridge].device : 0);
                } else if (k < -1 && nodes[i].bridge < 0) {
                    int side = -2 - k, axis = side % 4;
                    if (axis != 0 && axis != 2)
                        continue;
                    float c = axis == 0 ? a.x : a.z, d = axis == 0 ? b.x : b.z;
                    if (std::abs(c - d) > .01f)
                        continue;
                    if ((axis == 0 ? a.z : a.x) > (axis == 0 ? b.z : b.x))
                        std::swap(a, b);
                    external[{axis, int(std::lround(c * 100))}].push_back({i, side, a, b});
                }
            }
        }
        for (auto &[key, ps] : external) {
            checkpoint();
            int axis = key.first;
            auto h = [&](Point p) { return axis == 0 ? p.z : p.x; };
            auto at = [&](Point a, Point b, float x) { return mix(a, b, (x - h(a)) / (h(b) - h(a))); };
            for (size_t i = 0; i < ps.size(); ++i)
                for (size_t j = i + 1; j < ps.size(); ++j) {
                    auto a = ps[i], b = ps[j];
                    if (std::abs(a.side - b.side) != 4)
                        continue;
                    float lo = std::max(h(a.a), h(b.a)), hi = std::min(h(a.b), h(b.b));
                    if (hi - lo < .15f)
                        continue;
                    if (std::abs(at(a.a, a.b, lo).y - at(b.a, b.b, lo).y) > .39f ||
                        std::abs(at(a.a, a.b, hi).y - at(b.a, b.b, hi).y) > .39f)
                        continue;
                    auto x = at(a.a, a.b, (lo + hi) * .5f), y = at(b.a, b.b, (lo + hi) * .5f);
                    // Tile rim vertices may have simplified heights. Match the
                    // actual detailed surfaces just like an intra-tile portal;
                    // otherwise the rendered/followed route jumps vertically
                    // between a refined walk segment and a coarse portal.
                    x=on_face(a.node,x);
                    y=on_face(b.node,y);
                    if (std::abs(x.y-y.y)>.39f) continue;
                    edge(a.node, b.node, x, y, Action::walk);
                    edge(b.node, a.node, y, x, Action::walk);
                }
        }
    }
    void build_bridge_access() {
        for (const auto &bridge : bridges) {
            const auto extent = bridge.snap_extent;
            const float radius = std::hypot(extent.x, extent.z);
            for (int i = bridge.begin; i < bridge.end; ++i) {
                const auto &f = nodes[i].face;
                if (f.area)
                    continue;
                for (unsigned k = 0; k < f.count; ++k) {
                    if (f.neighbours[k] >= 0)
                        continue;
                    Point a = f.points[k], b = f.points[(k + 1) % f.count];
                    int steps = std::max(1, int(std::ceil(distance(a, b) / .5f)));
                    for (int j = 0; j <= steps; ++j) {
                        checkpoint();
                        auto p = on_face(i, mix(a, b, float(j) / steps));
                        for (int shore : nearby(p, radius)) {
                            // Use the installation's ordinary navigation shore,
                            // never a different conditional bridge or a guessed prop top.
                            if (shore >= int(scene.faces.size()))
                                continue;
                            auto q = on_face(shore, p);
                            if (std::abs(p.x - q.x) > extent.x ||
                                std::abs(p.y - q.y) > std::min(extent.y, .39f) ||
                                std::abs(p.z - q.z) > extent.z || wall(p, q) == 2)
                                continue;
                            edge(i, shore, p, q, Action::bridge, true, false, bridge.device);
                            edge(shore, i, q, p, Action::bridge, true, false, bridge.device);
                        }
                    }
                }
            }
        }
    }
    void build_devices() {
        for (const auto &link : scene.connections) {
            checkpoint();
            if ((link.kind != "jump" && link.kind != "lift" && link.kind != "rope" &&
                 link.kind != "platform") ||
                link.points.size() < 2)
                continue;
            Action action = link.kind == "lift"       ? Action::lift
                            : link.kind == "rope"     ? Action::rope
                            : link.kind == "platform" ? Action::platform
                                                      : Action::assisted;
            for (size_t i = 0; i < link.points.size(); ++i)
                for (size_t j = 0; j < link.points.size(); ++j) {
                    if (i == j || (link.kind == "jump" && i != 0))
                        continue;
                    Point a = link.points[i], b = link.points[j];
                    bool access_a = action != Action::lift, access_b = access_a;
                    for (auto button : link.buttons) {
                        if (button.stop == i) {
                            a = button.position;
                            access_a = true;
                        }
                        if (button.stop == j) {
                            b = button.position;
                            access_b = true;
                        }
                    }
                    if (!access_a || !access_b)
                        continue;
                    // Platform waypoints refer to the moving object's centre,
                    // not the edge of its boarding surface. Keep the boarding
                    // gap within a normal jump estimate, and mark it conditional.
                    float access_radius = 1.5f;
                    if (action == Action::platform)
                        access_radius =
                            movement.reach(traversal::Gait::run, drop_time(0)) - movement.body_radius;
                    auto u = snap(a, access_radius, 1.25f, 2), v = snap(b, access_radius, 1.25f, 2);
                    if (u.face < 0 || v.face < 0)
                        continue;
                    if (action == Action::platform && (wall(u.point, a) == 2 || wall(v.point, b) == 2))
                        continue;
                    edge(u.face, v.face, u.point, v.point, action, true, false, link.source,
                         action == Action::lift ? std::array{int(i), int(j)} : std::array{-1, -1});
                }
        }
    }
    void prepare_air() {
        if (air_prepared)
            return;
        stats.phase = "prepare";
        // Boundary samples retain multiple launch locations, rather than joining component centroids.
        boundary_points.resize(nodes.size());
        upper_checked.resize(nodes.size());
        for (int i = 0; i < int(nodes.size()); ++i) {
            if ((i & 1023) == 0)
                checkpoint();
            auto &n = nodes[i];
            if (n.face.area)
                continue;
            for (unsigned k = 0; k < n.face.count; ++k)
                if (n.face.neighbours[k] < 0) {
                    auto a = n.face.points[k], b = n.face.points[(k + 1) % n.face.count];
                    int count = std::clamp(int(horizontal(a, b) / 1.5f), 1, 8);
                    for (int j = 0; j < count; ++j) {
                        auto p = mix(a, b, (j + .5f) / count);
                        auto inward = sub(n.center, p);
                        float d = horizontal(n.center, p);
                        if (d > .01f)
                            p = add(p, mul(inward, std::min(.4f / d, .7f)));
                        p = on_face(i, p);
                        Launch l{i, p};
                        launches[cell(p, 8)].push_back(l);
                        air_launches.push_back(l);
                        boundary_points[i].push_back(p);
                    }
                }
        }
        std::vector<int> component(nodes.size(), -1);
        int nc = 0;
        for (int i = 0; i < int(nodes.size()); ++i)
            if (component[i] < 0) {
                std::vector<int> todo{i};
                component[i] = nc++;
                for (size_t k = 0; k < todo.size(); ++k)
                    for (int id : nodes[todo[k]].out)
                        if ((edges[id].action == Action::walk || edges[id].action == Action::bridge) &&
                            component[edges[id].to] < 0) {
                            component[edges[id].to] = component[i];
                            todo.push_back(edges[id].to);
                        }
            }
        walk_component = component;
        // Keep the legacy optimistic components for geometry-only diagnostics.
        // Strict navigation cannot prune real jumps merely because a currently
        // absent bridge would have connected the two shores.
        component.assign(nodes.size(), -1);
        nc = 0;
        for (int i = 0; i < int(nodes.size()); ++i)
            if (component[i] < 0) {
                std::vector<int> todo{i};
                component[i] = nc++;
                for (size_t k = 0; k < todo.size(); ++k)
                    for (int id : nodes[todo[k]].out)
                        if (edges[id].action == Action::walk && component[edges[id].to] < 0) {
                            component[edges[id].to] = component[i];
                            todo.push_back(edges[id].to);
                        }
            }
        static_walk_component = std::move(component);
        air_prepared = true;
    }
    bool build_air(bool bridges_only = false, int start = -1, int goal = -1, bool exhaustive = false) {
        prepare_air();
        stats.phase = bridges_only ? "bridge_air" : "air";
        auto visit = [&](size_t index) {
            auto a = air_launches[index];
            auto c = cell(a.p, 8);
            for (int dx = -1; dx <= 1; ++dx)
                for (int dz = -1; dz <= 1; ++dz) {
                    auto it = launches.find({c.first + dx, c.second + dz});
                    if (it == launches.end())
                        continue;
                    for (auto b : it->second) {
                        try_air(a, b);
                        if (bridges_only)
                            try_air(b, a);
                    }
                }
        };
        if (bridges_only) {
            for (size_t index = 0; index < air_launches.size(); ++index) {
                if ((index & 127) == 0)
                    checkpoint();
                if (nodes[air_launches[index].face].bridge >= 0)
                    visit(index);
            }
            return true;
        }
        if (air_order.empty()) {
            air_order.resize(air_launches.size());
            std::iota(air_order.begin(), air_order.end(), size_t{0});
            auto priority = [&](size_t i) {
                auto from = sub(air_launches[i].p, nodes[start].center);
                auto to = sub(air_launches[i].p, goal == target_set ? airborne_target : nodes[goal].center);
                return std::min(dot(from, from), dot(to, to));
            };
            std::stable_sort(air_order.begin(), air_order.end(),
                             [&](size_t a, size_t b) { return priority(a) < priority(b); });
        }
        size_t batch_edges = edges.size(), batch_launches = 0;
        while (air_cursor < air_order.size()) {
            if ((batch_launches & 63) == 0)
                checkpoint();
            visit(air_order[air_cursor]);
            // Advance only after every destination for this launch was checked.
            // Early completion keeps the entire unvisited suffix for later goals.
            ++air_cursor;
            if (++batch_launches == 64) {
                if (edges.size() != batch_edges) {
                    cached_goal = -1;
                    reverse(goal);
                    if (!exhaustive && std::isfinite(distances[start]))
                        return air_cursor == air_order.size();
                }
                batch_edges = edges.size();
                batch_launches = 0;
            }
        }
        return true;
    }
    static std::array<std::uint32_t, 3> pose_key(Point p) {
        return {std::bit_cast<std::uint32_t>(p.x), std::bit_cast<std::uint32_t>(p.y),
                std::bit_cast<std::uint32_t>(p.z)};
    }
    bool body_clear(Point a, Point b) const {
        ++stats.body_calls;
        const auto known = launch_clear_cache.find(pose_key(b));
        if (known != launch_clear_cache.end() && !known->second)
            return false;
        if (wall(a, b) == 2)
            return false;
        const auto *obstacles = scene.surfaces ? scene.surfaces->obstacles.get() : nullptr;
        const float radius = movement.body_radius, height = movement.body_height;
        // Enclose every original swept line and vertical strut, including
        // non-default movement profiles. Broad phase only removes empty work;
        // any overlapping leaf still executes the unchanged precise queries.
        const float horizontal_extent = std::abs(radius);
        float lower_offset = std::min({.08f, radius, height * .5f, height, height - radius});
        float upper_offset = std::max({.08f, radius, height * .5f, height, height - radius});
        Point lo{std::min(a.x, b.x) - horizontal_extent, std::min(a.y, b.y) + lower_offset,
                 std::min(a.z, b.z) - horizontal_extent};
        Point hi{std::max(a.x, b.x) + horizontal_extent, std::max(a.y, b.y) + upper_offset,
                 std::max(a.z, b.z) + horizontal_extent};
        if (obstacles && !obstacles->terrain.overlaps_bounds(lo, hi))
            obstacles = nullptr;
        const bool check_decks = decks->overlaps_bounds(lo, hi);
        stats.solid_broadphase_hits += obstacles != nullptr;
        stats.deck_broadphase_hits += check_decks;
        if (!obstacles && !check_decks)
            return true;
        auto blocked = [&](Point from, Point to) {
            if (collect_rays) {
                collect_rays->push_back({from, 0, to, 0});
                return false;
            }
            return (obstacles && obstacles->terrain.intersects_segment(from, to)) ||
                   (check_decks && decks->intersects_segment(from, to));
        };
        // A sampled capsule envelope: swept feet/waist/head paths plus vertical
        // body struts, at the centre and four radial offsets. Rounded foot/head
        // offsets avoid treating the supporting slope as a cylindrical corner.
        // This remains an approximation, not an engine capsule cast.
        for (auto offset : {Point{}, Point{radius, 0, 0}, Point{-radius, 0, 0}, Point{0, 0, radius},
                            Point{0, 0, -radius}}) {
            bool centre = offset.x == 0 && offset.z == 0;
            float foot = centre ? .08f : radius, head = centre ? height : height - radius;
            for (float y : {foot, height * .5f, head}) {
                offset.y = y;
                if (blocked(add(a, offset), add(b, offset)))
                    return false;
            }
            offset.y = foot;
            auto low = add(b, offset);
            offset.y = head;
            if (known == launch_clear_cache.end() && blocked(low, add(b, offset)))
                return false;
        }
        return true;
    }
    bool runup_clear(int source, Point a, Point b, traversal::Gait gait) const {
        ++stats.runup_calls;
        const float length = movement.runup(gait), d = horizontal(a, b);
        if (d < .001f) return body_clear(a, a); // vertical jump, with a validated landing
        Point back = add(a, mul(sub(a, b), length / d));
        back.y = a.y;
        struct Coverage {
            float lo, hi;
            int face;
        };
        std::vector<Coverage> covered;
        auto on_support = [&](int face, Point p) {
            auto q = on_face(face, p);
            return horizontal(p, q) <= .002f && std::abs(q.y - a.y) <= .4f;
        };
        if (on_support(source, back))
            covered.push_back({0, 1, source}); // Convex source polygon covers the whole segment.
        else {
            // Clip the complete run-up segment against same-component convex
            // polygons. Checking only the two end points can jump over a hole.
            auto delta = sub(a, back);
            for (int i : nearby(mix(back, a, .5f), length * .5f + .01f)) {
                // A source bridge polygon is already a dependency of its jump;
                // additional dynamic polygons cannot secretly supply run-up for
                // an otherwise ordinary, device-free edge.
                if (mechanism_snapshot && nodes[i].bridge >= 0)
                    continue;
                if (walk_group(i) != walk_group(source))
                    continue;
                const auto &f = nodes[i].face;
                float area = 0;
                for (unsigned k = 2; k < f.count; ++k) {
                    auto u = sub(f.points[k - 1], f.points[0]), v = sub(f.points[k], f.points[0]);
                    area += u.x * v.z - u.z * v.x;
                }
                if (std::abs(area) < 1e-6f)
                    continue;
                float sign = area > 0 ? 1.f : -1.f, lo = 0, hi = 1;
                for (unsigned k = 0; k < f.count && lo <= hi; ++k) {
                    auto edge = sub(f.points[(k + 1) % f.count], f.points[k]);
                    auto origin = sub(back, f.points[k]);
                    float value = sign * (edge.x * origin.z - edge.z * origin.x);
                    float slope = sign * (edge.x * delta.z - edge.z * delta.x);
                    float tolerance = 1e-4f * std::hypot(edge.x, edge.z);
                    if (std::abs(slope) < 1e-8f) {
                        if (value < -tolerance)
                            hi = -1;
                    } else if (slope > 0)
                        lo = std::max(lo, (-tolerance - value) / slope);
                    else
                        hi = std::min(hi, (-tolerance - value) / slope);
                }
                if (lo <= hi && on_support(i, mix(back, a, lo)) && on_support(i, mix(back, a, hi)) &&
                    on_support(i, mix(back, a, (lo + hi) * .5f)))
                    covered.push_back({lo, hi, i});
            }
            std::sort(covered.begin(), covered.end(), [](auto u, auto v) { return u.lo < v.lo; });
            float end = 0;
            for (auto c : covered) {
                if (c.lo > end + 1e-4f)
                    return false;
                end = std::max(end, c.hi);
            }
            if (end < 1.f - 1e-4f)
                return false;
        }
        auto support_at = [&](float t) -> std::optional<Point> {
            Point p = mix(back, a, t), support{};
            float best = INFINITY;
            for (auto c : covered) {
                if (t < c.lo - 1e-5f || t > c.hi + 1e-5f)
                    continue;
                auto q = on_face(c.face, p);
                float dy = std::abs(q.y - a.y);
                if (horizontal(q, p) <= .002f && dy <= .4f && dy < best) {
                    support = q;
                    best = dy;
                }
            }
            return std::isfinite(best) ? std::optional<Point>{support} : std::nullopt;
        };
        // Use the exact support selected by the original final run-up sample,
        // not a rounded launch coordinate or a different on_face projection.
        auto launch = support_at(1);
        if (!launch)
            return false;
        auto key = pose_key(*launch);
        auto found = launch_clear_cache.find(key);
        if (found == launch_clear_cache.end())
            found = launch_clear_cache.emplace(key, body_clear(*launch, *launch)).first;
        if (!found->second)
            return false;
        std::vector<float> samples{0, 1};
        for (auto c : covered) {
            samples.push_back(c.lo);
            samples.push_back(c.hi);
        }
        int steps = std::max(1, int(std::ceil(length / .08f)));
        for (int i = 1; i < steps; ++i)
            samples.push_back(float(i) / steps);
        std::sort(samples.begin(), samples.end());
        Point previous{};
        bool first = true;
        for (float t : samples) {
            auto support = support_at(t);
            if (!support || (!first && std::abs(support->y - previous.y) > .4f) ||
                !body_clear(first ? *support : previous, *support))
                return false;
            previous = *support;
            first = false;
        }
        return true;
    }
    Point flight_point(Point a, Point b, traversal::Gait gait, float t, float seconds) const {
        if (t >= seconds) return b;
        const float up = std::sqrt(2 * movement.height / movement.gravity), down = up + movement.apex_time;
        auto p = mix(a, b, movement.reach(gait, t) / movement.reach(gait, seconds));
        const float left = std::max(0.f, up - t), right = std::max(0.f, t - down);
        p.y = a.y + movement.height - .5f * movement.gravity * left * left - movement.fallen_distance(right);
        return p;
    }
    bool flight_clear(int source, Point a, Point b, traversal::Gait gait, float seconds,
                      std::vector<CollisionRay> *batch = nullptr) const {
        if (defer_validation && options.lazy_validation)
            return true;
        ++stats.flight_calls;
        // The last flight sample is exactly b and necessarily checks this pose.
        // Reject an occupied landing before tracing the rest of a long descent.
        auto landing_key = pose_key(b);
        auto landing = launch_clear_cache.find(landing_key);
        if (landing == launch_clear_cache.end())
            landing = launch_clear_cache.emplace(landing_key, body_clear(b, b)).first;
        if (!landing->second)
            return false;
        if (!runup_clear(source, a, b, gait))
            return false;
        Point previous = a;
        int count = std::max(24, int(std::ceil(seconds / .04f)));
        for (int i = 1; i <= count; ++i) {
            ++stats.flight_steps;
            if ((i & 15) == 0)
                checkpoint();
            float t = seconds * i / count;
            auto p = flight_point(a, b, gait, t, seconds);
            collect_rays = batch;
            const bool clear = body_clear(previous, p);
            collect_rays = nullptr;
            if (!clear)
                return false;
            previous = p;
        }
        return true;
    }
    void try_air(Launch a, Launch b) {
        ++stats.air_pairs;
        if (walk_group(a.face) == walk_group(b.face))
            return;
        float d = horizontal(a.p, b.p), dy = b.p.y - a.p.y;
        if (d < .65f || d > 8 || dy > movement.height || dy < -24)
            return;
        auto action = dy < -.6f ? Action::drop : Action::jump;
        float cost = distance(nodes[a.face].center, a.p) + distance(a.p, b.p) +
                     distance(b.p, nodes[b.face].center) + (action == Action::drop ? 25.f : 9.f);
        bool dominated = false;
        for (int id : nodes[a.face].out) {
            auto &e = edges[id];
            if (e.validation == 0 && e.to == b.face && e.action == action && e.cost <= cost) {
                dominated = true;
                break;
            }
        }
        if (dominated)
            return;
        if (action == Action::drop) {
            auto sprint = descending_jump(a.face, a.p, b.p);
            if (sprint)
                edge(a.face, b.face, a.p, b.p, action, true, *sprint);
            return;
        }
        bool sprint = false;
        float seconds = 0;
        if (dy >= 0) {
            auto j = movement.plan(a.p, b.p,
                                   scene.surfaces ? std::span<const traversal::AirWall>(scene.surfaces->walls)
                                                  : std::span<const traversal::AirWall>{});
            if (!j)
                return;
            sprint = j->gait == traversal::Gait::sprint;
            seconds = j->seconds;
        } else {
            seconds = std::sqrt(2 * movement.height / movement.gravity) + movement.apex_time +
                      std::sqrt(2 * (movement.height - dy) / movement.falling_gravity);
            if (d > movement.reach(traversal::Gait::sprint, seconds))
                return;
            sprint = d > movement.reach(traversal::Gait::run, seconds);
        }
        if (flight_clear(a.face, a.p, b.p, sprint ? traversal::Gait::sprint : traversal::Gait::run, seconds))
            edge(a.face, b.face, a.p, b.p, action, true, sprint);
    }
    float drop_time(float height) const {
        return std::sqrt(2 * movement.height / movement.gravity) + movement.apex_time +
               movement.falling_time(movement.height + height);
    }
    std::optional<bool> descending_jump(int source, Point a, Point b) const {
        ++stats.descending_calls;
        float drop = a.y - b.y, d = horizontal(a, b);
        if (drop < .6f || d < .1f)
            return {};
        float seconds = drop_time(drop);
        if (d > movement.reach(traversal::Gait::sprint, seconds))
            return {};
        bool sprint = d > movement.reach(traversal::Gait::run, seconds);
        if (!flight_clear(source, a, b, sprint ? traversal::Gait::sprint : traversal::Gait::run, seconds))
            return {};
        return sprint;
    }
    void build_upper_approaches(int start, int goal,
                                size_t landing_budget = std::numeric_limits<size_t>::max(),
                                size_t pair_budget = std::numeric_limits<size_t>::max(), bool exhaustive = false) {
        stats.phase = "upper";
        // Expand the reverse frontier: landing platforms -> platforms above them.
        // Every new edge remains directed downwards. No fixed vertical cutoff.
        if (upper_goal != goal) {
            std::fill(upper_checked.begin(), upper_checked.end(), false);
            upper_goal = goal;
        }
        size_t processed = 0, processed_pairs = 0;
        auto start_distance = [&](int i) {
            auto delta = sub(nodes[i].center, nodes[start].center);
            return dot(delta, delta);
        };
        while (exhaustive || !std::isfinite(distances[start])) {
            std::vector<int> frontier;
            for (int i = 0; i < int(nodes.size()); ++i)
                if (std::isfinite(distances[i]) && !upper_checked[i])
                    frontier.push_back(i);
            if (frontier.empty())
                break;
            std::stable_sort(frontier.begin(), frontier.end(),
                             [&](int a, int b) { return start_distance(a) < start_distance(b); });
            size_t before = edges.size();
            size_t batch_edges = before, batch_landings = 0;
            for (int landing : frontier) {
                checkpoint();
                auto points = boundary_points[landing];
                points.push_back(nodes[landing].center);
                float radius = movement.reach(traversal::Gait::sprint,
                                              drop_time(std::max(0.f, highest - nodes[landing].center.y)));
                for (unsigned k = 0; k < nodes[landing].face.count; ++k) {
                    auto p = nodes[landing].face.points[k];
                    radius = std::max(radius, horizontal(p, nodes[landing].center) +
                                                  movement.reach(traversal::Gait::sprint,
                                                                 drop_time(std::max(0.f, highest - p.y))));
                }
                auto sources = nearby(nodes[landing].center, radius);
                std::stable_sort(sources.begin(), sources.end(), [&](int a, int b) {
                    bool a_reachable = walk_group(a) == walk_group(start);
                    bool b_reachable = walk_group(b) == walk_group(start);
                    return a_reachable != b_reachable ? a_reachable : start_distance(a) < start_distance(b);
                });
                for (int source : sources) {
                    checkpoint();
                    if (!exhaustive && std::isfinite(distances[source]) && !options.lazy_validation)
                        continue;
                    for (auto a : boundary_points[source]) {
                        auto projected = on_face(landing, a);
                        // Also try an interior landing below an overhang, not just its rim.
                        for (size_t j = 0; j <= points.size(); ++j) {
                            if (processed_pairs++ >= pair_budget) {
                                // A single dense landing can contain thousands of
                                // candidate pairs. Yield without marking that face
                                // complete; the unlimited continuation will revisit it.
                                if (edges.size() != batch_edges) {
                                    cached_goal = -1;
                                    reverse(goal);
                                }
                                return;
                            }
                            ++stats.upper_pairs;
                            auto b = j < points.size() ? points[j] : projected;
                            float cost = distance(nodes[source].center, a) + distance(a, b) +
                                         distance(b, nodes[landing].center) + 25.f;
                            bool dominated = false;
                            for (int id : nodes[source].out) {
                                const auto &e = edges[id];
                                if (e.validation == 0 && e.to == landing && e.action == Action::drop &&
                                    e.cost <= cost) {
                                    dominated = true;
                                    break;
                                }
                            }
                            if (dominated)
                                continue;
                            auto sprint = descending_jump(source, a, b);
                            if (!sprint)
                                continue;
                            size_t old_edges = edges.size();
                            edge(source, landing, a, b, Action::drop, true, *sprint);
                            if (edges.size() != old_edges &&
                                walk_group(source) == walk_group(start)) {
                                cached_goal = -1;
                                reverse(goal);
                                if (!exhaustive && std::isfinite(distances[start]))
                                    return;
                            }
                        }
                    }
                }
                upper_checked[landing] = true;
                if (++processed >= landing_budget) {
                    // A work batch, not a spatial cutoff: retain checked faces
                    // and publish all new edges before yielding to ordinary air
                    // expansion. A later call resumes every remaining landing.
                    if (edges.size() != batch_edges) {
                        cached_goal = -1;
                        reverse(goal);
                    }
                    return;
                }
                // Devices can connect the start to a newly found source even
                // when they are not in the same walking component. Publish
                // reverse reachability in batches instead of scanning the
                // entire previous frontier after a usable route already exists.
                if (++batch_landings % 64 == 0 && edges.size() != batch_edges) {
                    cached_goal = -1;
                    reverse(goal);
                    if (!exhaustive && std::isfinite(distances[start]))
                        return;
                    batch_edges = edges.size();
                }
            }
            if (edges.size() == before)
                break;
            cached_goal = -1;
            reverse(goal);
        }
    }
    std::vector<Candidate> candidates(const TrackingTarget &t) const {
        Point p{t.x, t.y, t.z};
        std::vector<Candidate> result;
        for (int i : nearby(p, 1.5f)) {
            auto q = on_face(i, p);
            if (horizontal(q, p) > 1.5f)
                continue;
            if (!t.unresolved_height() && (q.y > p.y + 1 || q.y < p.y - 3))
                continue;
            Candidate c{q, i};
            for (const auto &r : scene.floors)
                for (const auto &s : r.at("shapeList"))
                    if (inside_shape(s, add(q, {0, .15f, 0}))) {
                        int tier = r.value("mapRegionId", -1), ix = r.value("tierIndex", -1);
                        bool match = t.tier > 0 ? tier == t.tier : (t.tier_index > 0 && ix == t.tier_index);
                        if (c.tier < 0 || match) {
                            c.tier = tier;
                            c.tier_index = ix;
                            c.matches_tier = match;
                        }
                    }
            auto existing = std::find_if(result.begin(), result.end(),
                                         [&](auto a) { return std::abs(a.point.y - q.y) < .65f; });
            if (existing == result.end())
                result.push_back(c);
            else if ((c.matches_tier && !existing->matches_tier) ||
                     (c.matches_tier == existing->matches_tier &&
                      horizontal(q, p) < horizontal(existing->point, p)))
                *existing = c;
        }
        std::sort(result.begin(), result.end(), [](auto a, auto b) { return a.point.y < b.point.y; });
        return result;
    }
    void reverse(int goal) {
        if (cached_goal == goal)
            return;
        const char *previous_phase = stats.phase;
        const auto search_begin = Clock::now();
        stats.phase = "reverse";
        distances.assign(nodes.size(), INFINITY);
        next.assign(nodes.size(), -1);
        using Q = std::pair<float, int>;
        std::priority_queue<Q, std::vector<Q>, std::greater<Q>> q;
        if (goal == target_set) {
            for (const auto &t : terminals)
                if (!t.disabled && t.cost < distances[t.support.face]) {
                    distances[t.support.face] = t.cost;
                    q.emplace(t.cost, t.support.face);
                }
        } else {
            q.emplace(0, goal);
            distances[goal] = 0;
        }
        size_t count = 0;
        while (!q.empty()) {
            if ((++count & 1023) == 0)
                checkpoint();
            auto [d, v] = q.top();
            q.pop();
            if (d != distances[v])
                continue;
            for (int id : nodes[v].in) {
                auto &e = edges[id];
                if (e.validation == 2)
                    continue;
                float nd = d + e.cost;
                if (nd >= distances[e.from])
                    continue;
                distances[e.from] = nd;
                next[e.from] = id;
                q.emplace(nd, e.from);
            }
        }
        cached_goal = goal;
        progress.search_ms += std::chrono::duration<double, std::milli>(Clock::now() - search_begin).count();
        stats.phase = previous_phase;
    }
    void ensure_gpu() {
        if (gpu_attempted || !options.gpu)
            return;
        gpu_attempted = true;
        const char *phase = stats.phase;
        stats.phase = "gpu_upload";
        publish(true);
        try {
            auto candidate = std::make_unique<GpuCollision>();
            std::vector<auto_camera::Terrain::ComputeNode> packed_nodes;
            std::vector<auto_camera::Terrain::ComputeTriangle> packed_triangles;
            auto abort = [&] {
                publish();
                return cancel && cancel();
            };
            if (scene.surfaces && scene.surfaces->obstacles)
                scene.surfaces->obstacles->terrain.append_compute(packed_nodes, packed_triangles, abort);
            checkpoint();
            decks->append_compute(packed_nodes, packed_triangles, abort);
            candidate->upload(packed_nodes, packed_triangles, abort);
            gpu = std::move(candidate);
            progress.backend = "Vulkan compute";
        } catch (const std::exception &e) {
            checkpoint();
            progress.backend = "CPU";
            progress.fallback = e.what();
        }
        stats.phase = phase;
        publish(true);
    }
    float flight_seconds(const Edge &e) const {
        float dy = e.b.y - e.a.y;
        if (e.action == Action::drop)
            return drop_time(-dy);
        if (dy < 0)
            return std::sqrt(2 * movement.height / movement.gravity) + movement.apex_time +
                   std::sqrt(2 * (movement.height - dy) / movement.falling_gravity);
        auto plan = movement.plan(e.a, e.b,
                                  scene.surfaces ? std::span<const traversal::AirWall>(scene.surfaces->walls)
                                                 : std::span<const traversal::AirWall>{});
        return plan ? plan->seconds : -1;
    }
    bool validate_path(int start, int goal) {
        std::vector<int> pending;
        for (int node = start, hops = 0; node != goal && hops < int(nodes.size()); ++hops) {
            if (next[node] < 0)
                return false;
            const auto &e = edges[next[node]];
            if (e.validation == 1)
                pending.push_back(next[node]);
            node = e.to;
        }
        return validate_edges(std::move(pending), goal);
    }
    bool validate_edges(std::vector<int> pending, int goal) {
        if (pending.empty())
            return true;
        // A blocked take-off often has dozens of alternative samples on the
        // same platforms. Validate these together rather than rerunning a full
        // shortest-path search after rejecting each sample individually.
        const auto path_pending = pending;
        std::set<int> selected(pending.begin(), pending.end());
        for (int id : path_pending) {
            const auto &candidate = edges[id];
            for (int other : nodes[candidate.from].out) {
                const auto &alternative = edges[other];
                if (alternative.validation == 1 && selected.insert(other).second)
                    pending.push_back(other);
                if (pending.size() >= 128)
                    break;
            }
            if (pending.size() >= 128)
                break;
        }
        const auto begin = Clock::now();
        stats.phase = "collision";
        publish();
        // Gather independent candidate trajectories; the expensive scene mesh
        // queries execute together. Run-up/support/known air walls stay on CPU.
        std::vector<CollisionRay> rays;
        struct Work {
            int id;
            size_t begin, end;
            float seconds;
        };
        std::vector<Work> work;
        bool valid = true;
        for (int id : pending) {
            checkpoint();
            auto &e = edges[id];
            float seconds = flight_seconds(e);
            size_t first = rays.size();
            bool clear =
                seconds > 0 &&
                flight_clear(e.from, e.a, e.b, e.sprint ? traversal::Gait::sprint : traversal::Gait::run,
                             seconds, options.gpu ? &rays : nullptr);
            if (!clear) {
                e.validation = 2;
                ++progress.rejected;
                valid = false;
                rays.resize(first);
            } else if (options.gpu)
                work.push_back({id, first, rays.size(), seconds});
            else {
                e.validation = 0;
                ++progress.validated;
            }
        }
        // Small batches are cheaper on CPU; use the GPU for real bulk work.
        if (rays.size() >= 512)
            ensure_gpu();
        std::vector<std::uint32_t> hits;
        if (gpu && !rays.empty()) {
            try {
                hits = gpu->trace(rays, [&] {
                    publish();
                    return cancel && cancel();
                });
            } catch (const std::exception &e) {
                checkpoint();
                progress.fallback = e.what();
                progress.backend = "CPU";
                gpu.reset();
            }
        }
        for (const auto &w : work) {
            checkpoint();
            auto &e = edges[w.id];
            bool blocked = false;
            if (!hits.empty()) {
                for (size_t i = w.begin; i < w.end; i++)
                    if (hits[i]) {
                        // Confirm GPU hits at CPU tolerances. A rare floating-point
                        // disagreement falls back to the full CPU predicate.
                        const auto &r = rays[i];
                        blocked = (scene.surfaces && scene.surfaces->obstacles &&
                                   scene.surfaces->obstacles->terrain.intersects_segment(r.a, r.b)) ||
                                  decks->intersects_segment(r.a, r.b);
                        if (blocked)
                            break;
                    }
            }
            // Accepted trajectories always retain the CPU oracle, including
            // run-up and body envelope checks. No GPU miss can invent a path.
            if (!blocked)
                blocked = !flight_clear(e.from, e.a, e.b,
                                        e.sprint ? traversal::Gait::sprint : traversal::Gait::run, w.seconds);
            e.validation = blocked ? 2 : 0;
            if (blocked) {
                ++progress.rejected;
                valid = false;
            } else
                ++progress.validated;
        }
        progress.collision_ms += std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
        publish();
        if (!valid) {
            cached_goal = -1;
            reverse(goal);
        }
        return valid;
    }
    struct Activation {
        std::uint64_t control = 0;
        int face = -1;
        Point point;
        Unlocks targets;
    };
    struct MechanismStep {
        int edge = -1, activation = -1;
    };
    std::vector<Activation> activations(bool &unknown) const {
        std::vector<Activation> out;
        if (!mechanism_context || !options.allow_activation)
            return out;
        std::map<std::uint64_t, std::string> kinds;
        for (const auto &link : scene.connections)
            if (link.kind != "control")
                kinds.emplace(link.source, link.kind);
        for (const auto &control : mechanism_snapshot->controls) {
            auto target = mechanism_states.find(control.target);
            auto kind = kinds.find(control.target);
            if (!control.id || target == mechanism_states.end() || kind == kinds.end() ||
                target->second.availability != mechanisms::Availability::closed)
                continue;
            if (kind->second != "bridge" && kind->second != "rope") {
                unknown |= control.can_activate != mechanisms::TriState::no;
                continue;
            }
            if (control.can_activate == mechanisms::TriState::unknown)
                unknown = true;
            if (control.can_activate != mechanisms::TriState::yes || !control.permanent_unlock ||
                !target->second.permanent_unlock) {
                unknown |= control.can_activate == mechanisms::TriState::yes &&
                           (!control.permanent_unlock || !target->second.permanent_unlock);
                continue;
            }
            Point position{control.position.x, control.position.y, control.position.z};
            if (!finite(position)) {
                unknown = true;
                continue;
            }
            // This snap locates the real control's interaction floor. It may be
            // on a bridge unlocked earlier in the SAME path, so state filtering
            // happens when the activation action is expanded, not here.
            auto surface = snap(position, 1.5f, 1.25f, 2.f);
            if (surface.face < 0) {
                unknown = true;
                continue;
            }
            if (wall(nodes[surface.face].center, surface.point) == 2)
                continue;
            auto existing = std::find_if(out.begin(), out.end(), [&](const auto &a) {
                return a.control == control.id && a.face == surface.face &&
                       distance(a.point, surface.point) < .01f;
            });
            if (existing == out.end()) {
                out.push_back({control.id, surface.face, surface.point, {control.target}});
            } else {
                existing->targets.push_back(control.target);
            }
        }
        for (auto &activation : out) {
            std::sort(activation.targets.begin(), activation.targets.end());
            activation.targets.erase(std::unique(activation.targets.begin(), activation.targets.end()),
                                     activation.targets.end());
        }
        return out;
    }
    bool unknown_device(std::uint64_t id) const {
        if (!id)
            return false;
        const auto it = mechanism_states.find(id);
        return it == mechanism_states.end() || it->second.availability == mechanisms::Availability::unknown;
    }
    std::optional<std::vector<MechanismStep>> search_mechanisms(
        int start, int goal, const std::vector<Activation> &controls, bool &unknown, bool &limit) {
        stats.phase = "mechanisms";
        publish(true);
        struct Label {
            int node, parent = -1;
            Unlocks unlocked;
            float cost = INFINITY;
            MechanismStep via;
        };
        using Key = std::pair<int, Unlocks>;
        std::map<Key, size_t> index;
        std::vector<Label> labels;
        std::vector<std::vector<int>> at(nodes.size());
        for (int i = 0; i < int(controls.size()); ++i)
            at[controls[i].face].push_back(i);
        std::vector<std::vector<int>> finish_at;
        if (goal == target_set) {
            finish_at.resize(nodes.size());
            for (int i = 0; i < int(terminals.size()); ++i)
                if (!terminals[i].disabled) finish_at[terminals[i].support.face].push_back(i);
        }
        using Entry = std::tuple<float, float, size_t>;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> queue;
        auto heuristic = [&](int n) {
            // The existing reverse graph ignores activation requirements. Its
            // distances are a lower bound, never permission to traverse a gate.
            return std::isfinite(distances[n]) ? distances[n] : 0.f;
        };
        auto offer = [&](int node, const Unlocks &unlocked, float cost, int parent, MechanismStep via) {
            auto key = Key{node, unlocked};
            auto found = index.find(key);
            if (found == index.end()) {
                if (labels.size() >= options.mechanism_state_limit) {
                    limit = true;
                    return;
                }
                size_t id = labels.size();
                index.emplace(std::move(key), id);
                labels.push_back({node, parent, unlocked, cost, via});
                queue.emplace(cost + heuristic(node), cost, id);
            } else if (cost < labels[found->second].cost) {
                auto &label = labels[found->second];
                label.cost = cost;
                label.parent = parent;
                label.via = via;
                queue.emplace(cost + heuristic(node), cost, found->second);
            }
        };
        offer(start, {}, 0, -1, {});
        terminal_selected = -1;
        float best_terminal_cost = INFINITY;
        int best_label = -1;
        auto finish = [&]() -> std::optional<std::vector<MechanismStep>> {
            if (best_label < 0) return {};
            std::vector<MechanismStep> path;
            for (int i = best_label; labels[i].parent >= 0; i = labels[i].parent)
                path.push_back(labels[i].via);
            std::reverse(path.begin(), path.end());
            return path;
        };
        size_t transitions = 0;
        while (!queue.empty() && !limit) {
            const auto [priority, cost, id] = queue.top();
            queue.pop();
            if (cost != labels[id].cost)
                continue;
            // offer() can reallocate labels, so never retain a reference to it.
            const auto current = labels[id];
            if (goal == target_set) {
                if (priority >= best_terminal_cost) return finish();
                for (int k : finish_at[current.node]) {
                    const auto &t = terminals[k];
                    if (t.disabled || t.support.face != current.node || !node_open(current.node, current.unlocked) ||
                        (t.landing >= 0 && !node_open(t.landing, current.unlocked))) continue;
                    const float total = cost + t.cost;
                    if (total < best_terminal_cost) {
                        best_terminal_cost = total;
                        best_label = int(id);
                        terminal_selected = k;
                    }
                }
            }
            if (current.node == goal) {
                std::vector<MechanismStep> path;
                for (int i = int(id); labels[i].parent >= 0; i = labels[i].parent)
                    path.push_back(labels[i].via);
                std::reverse(path.begin(), path.end());
                return path;
            }
            if ((transitions & 1023) == 0)
                checkpoint();
            for (int edge_id : nodes[current.node].out) {
                if (++transitions > options.mechanism_transition_limit) {
                    limit = true;
                    break;
                }
                if ((transitions & 1023) == 0)
                    checkpoint();
                const auto &edge = edges[edge_id];
                if (!edge_open(edge, current.unlocked)) {
                    if (edge.validation != 2) {
                        unknown |= unknown_device(edge.device);
                        for (int node : {edge.from, edge.to})
                            if (nodes[node].bridge >= 0)
                                unknown |= unknown_device(bridges[nodes[node].bridge].device);
                    }
                    continue;
                }
                offer(edge.to, current.unlocked, cost + edge.cost, int(id), {edge_id, -1});
                if (limit)
                    break;
            }
            for (int control_id : at[current.node]) {
                const auto &control = controls[control_id];
                if (!node_open(current.node, current.unlocked))
                    continue;
                Unlocks unlocked;
                std::set_union(current.unlocked.begin(), current.unlocked.end(),
                               control.targets.begin(), control.targets.end(), std::back_inserter(unlocked));
                if (unlocked == current.unlocked)
                    continue;
                // Account for physically visiting the switch; the predecessor
                // chain preserves it even when this requires an out-and-back.
                float extra = 2 * distance(nodes[current.node].center, control.point) + 3.f;
                offer(current.node, unlocked, cost + extra, int(id), {-1, control_id});
            }
        }
        return limit ? std::nullopt : finish();
    }
    Route mechanism_route(Candidate start, Candidate goal, Route out) {
        out.mechanism_revision = mechanism_snapshot ? mechanism_snapshot->revision : 0;
        const int search_goal = goal.face;
        bool unknown = mechanism_snapshot && !mechanism_context, limit = false;
        std::vector<Activation> controls;
        bool activation_phase = false;
        std::optional<std::vector<MechanismStep>> path;
        bool upper_complete = false;
        for (;;) {
            checkpoint();
            defer_validation = options.lazy_validation;
            reverse(goal.face);
            path = search_mechanisms(start.face, goal.face, controls, unknown, limit);
            if (limit)
                break;
            if (path) {
                defer_validation = false;
                if (search_goal == target_set && !validate_terminal(terminals[terminal_selected])) {
                    terminals[terminal_selected].disabled = true;
                    cached_goal = -1;
                    continue;
                }
                std::vector<int> pending;
                for (const auto &step : *path)
                    if (step.edge >= 0 && edges[step.edge].validation == 1)
                        pending.push_back(step.edge);
                std::sort(pending.begin(), pending.end());
                pending.erase(std::unique(pending.begin(), pending.end()), pending.end());
                if (validate_edges(std::move(pending), goal.face))
                    break;
                continue;
            }
            if (!bridge_air_built) {
                if (!bridges.empty())
                    build_air(true);
                bridge_air_built = true;
                cached_goal = -1;
                continue;
            }
            if (!air_built) {
                // An optimistic bridge may already reach the goal, so the old
                // early exit would never expand a genuine detour to its switch.
                air_built = build_air(false, start.face, goal.face, true);
                cached_goal = -1;
                continue;
            }
            if (!upper_complete) {
                prepare_air();
                // Controls are also landing-frontier goals. A long one-way drop
                // to a switch must be represented, without claiming a way back.
                std::set<int> destinations{goal.face};
                for (const auto &control : controls)
                    destinations.insert(control.face);
                for (int destination : destinations) {
                    cached_goal = -1;
                    reverse(destination);
                    build_upper_approaches(start.face, destination,
                        std::numeric_limits<size_t>::max(), std::numeric_limits<size_t>::max(), true);
                }
                upper_complete = true;
                cached_goal = -1;
                continue;
            }
            if (!activation_phase && options.allow_activation && mechanism_snapshot) {
                // Prefer a route that already works. Only a failed complete
                // usable-route search enables the physical switch-state search.
                activation_phase = true;
                controls = activations(unknown);
                if (!controls.empty()) {
                    upper_complete = false;
                    continue;
                }
            }
            break;
        }
        defer_validation = false;
        if (!path || limit) {
            out.status = limit || unknown ? Status::conditions_unconfirmed : Status::no_route;
            out.error = limit ? "mechanism-search-limit"
                             : unknown ? "mechanism-state-unknown" : "mechanism-disconnected";
            return out;
        }
        if (search_goal == target_set) {
            const auto &t = terminals[terminal_selected];
            goal = t.support;
            out.endpoint = t.kind;
            out.target_visible = t.visible;
            out.target_contact = t.contact;
            out.destination = t.kind == Endpoint::flight ? t.touchdown : goal.point;
            out.goal_face = t.kind == Endpoint::flight ? t.landing : goal.face;
            out.candidates = {goal};
            out.selected = 0;
        }
        int node = start.face;
        Point point = start.point;
        Unlocks unlocked;
        bool blocked = false;
        auto append = [&](Point a, Point b, Action action, bool check, bool sprint,
                          std::uint64_t device, std::uint64_t control = 0,
                          std::array<std::uint64_t, 2> supports = {}, std::array<int, 2> stops = {-1, -1}) {
            if (distance(a, b) < .01f && action != Action::activate && action != Action::jump && action != Action::drop)
                return;
            out.distance += distance(a, b);
            out.needs_check |= check;
            out.segments.push_back({a, b, action, check, sprint, device, control, supports, stops});
        };
        auto walk_line = [&](Point a, Point b, bool check) {
            int bridge = nodes[node].bridge;
            int count = std::max(1, int(distance(a, b) / .8f));
            Point previous = a;
            for (int i = 1; i <= count; ++i) {
                auto next_point = on_face(node, mix(a, b, i / float(count)));
                int w = wall(previous, next_point);
                blocked |= w == 2;
                append(previous, next_point, bridge >= 0 ? Action::bridge : Action::walk,
                       check || w == 1 || nodes[node].auxiliary, false,
                       bridge >= 0 ? bridges[bridge].device : 0);
                previous = next_point;
            }
        };
        auto walk_to = [&](Point destination, bool check) {
            if (wall(point, destination) == 2) {
                walk_line(point, nodes[node].center, check);
                walk_line(nodes[node].center, destination, check);
            } else
                walk_line(point, destination, check);
            point = destination;
        };
        for (const auto &step : *path) {
            checkpoint();
            if (step.activation >= 0) {
                const auto &control = controls[step.activation];
                walk_to(control.point, false);
                // Separate events preserve every effect of one verified action.
                for (auto target : control.targets)
                    if (!std::binary_search(unlocked.begin(), unlocked.end(), target))
                        append(point, point, Action::activate, false, false, target, control.control);
                Unlocks next_unlocks;
                std::set_union(unlocked.begin(), unlocked.end(), control.targets.begin(), control.targets.end(),
                               std::back_inserter(next_unlocks));
                unlocked = std::move(next_unlocks);
                continue;
            }
            const auto &edge = edges[step.edge];
            if (node != edge.from || !edge_open(edge, unlocked)) {
                blocked = true;
                break;
            }
            walk_to(edge.a, edge.check);
            const auto deck_device = [&](int face) -> std::uint64_t {
                return nodes[face].bridge >= 0 ? bridges[nodes[face].bridge].device : 0;
            };
            append(edge.a, edge.b, edge.action, edge.check, edge.sprint, edge.device, 0,
                   {deck_device(edge.from), deck_device(edge.to)}, edge.stops);
            node = edge.to;
            point = edge.b;
        }
        walk_to(goal.point, false);
        if (!blocked && node == goal.face && search_goal == target_set && out.endpoint == Endpoint::flight) {
            const auto &t = terminals[terminal_selected];
            const auto action = t.touchdown.y < goal.point.y - .6f ? Action::drop : Action::jump;
            const auto device = [&](int face) -> std::uint64_t {
                return nodes[face].bridge >= 0 ? bridges[nodes[face].bridge].device : 0;
            };
            append(goal.point, t.touchdown, action, true, t.sprint, 0, 0,
                   {device(goal.face), device(t.landing)});
            const int count = std::max(24, int(std::ceil(t.seconds / .04f)));
            for (int k = 0; k <= count; ++k)
                out.final_arc.push_back(flight_point(goal.point, t.touchdown,
                    t.sprint ? traversal::Gait::sprint : traversal::Gait::run, t.seconds * k / count, t.seconds));
        }
        if (blocked || node != goal.face) {
            out.segments.clear();
            out.distance = 0;
            out.status = Status::no_route;
            out.error = "blocked-mechanism-route";
        } else {
            const bool interaction = std::any_of(out.segments.begin(), out.segments.end(),
                                                [](const auto &s) { return s.action == Action::activate; });
            out.status = !interaction && out.endpoint != Endpoint::flight &&
                         distance(out.origin, out.destination) < 1.25f ? Status::arrived : Status::ready;
        }
        return out;
    }
    Point standing_point(int face, Point target) const {
        auto p = on_face(face, target);
        const auto &f = nodes[face].face;
        float clearance = INFINITY;
        for (unsigned k=0; k<f.count; ++k) {
            auto a=f.points[k], b=f.points[(k+1)%f.count], delta=sub(b,a), offset=sub(p,a);
            const float n=delta.x*delta.x+delta.z*delta.z;
            const float t=n > 1e-8f ? std::clamp((offset.x*delta.x+offset.z*delta.z)/n,0.f,1.f) : 0.f;
            clearance=std::min(clearance,horizontal(p,mix(a,b,t)));
        }
        if (clearance >= .45f) return p;
        const auto centre = nodes[face].center;
        const float d = horizontal(p, centre);
        if (d > .001f) p = on_face(face, mix(p, centre, std::min(1.f, .45f / d)));
        return p;
    }
    bool target_sight(Point feet) const {
        auto eye = add(feet, {0, movement.body_height * .85f, 0});
        if (wall(eye, airborne_target) != 0) return false;
        return !(scene.surfaces && scene.surfaces->obstacles &&
                 scene.surfaces->obstacles->terrain.intersects_segment(eye, airborne_target)) &&
               !decks->intersects_segment(eye, airborne_target);
    }
    bool body_touches(Point feet, Point target) const {
        // Deliberately use the player's body, not an invented collection radius.
        // Actual collection is still confirmed by the game, never by this estimate.
        auto centre = feet;
        centre.y = std::clamp(target.y, feet.y + movement.body_radius,
                            feet.y + movement.body_height - movement.body_radius);
        return distance(centre, target) <= movement.body_radius;
    }
    bool validate_terminal(const Terminal &t) const {
        if (!body_clear(t.support.point, t.support.point) ||
            !body_clear(nodes[t.support.face].center, t.support.point)) return false;
        if (t.kind == Endpoint::flight)
            return flight_clear(t.support.face, t.support.point, t.touchdown,
                t.sprint ? traversal::Gait::sprint : traversal::Gait::run, t.seconds);
        return t.kind != Endpoint::touch || target_sight(t.support.point);
    }
    Route airborne_route(Point player, Route out) {
        airborne_target = {out.target.x, out.target.y, out.target.z};
        const auto start = snap(player, .8f, .4f, .65f, bool(mechanism_snapshot));
        out.start_face = start.face;
        if (start.face < 0) {
            out.status = mechanism_snapshot ? Status::conditions_unconfirmed : Status::airborne;
            if (mechanism_snapshot) out.error = "current-support-unconfirmed";
            return out;
        }
        prepare_air();
        stats.phase = "target";
        publish(true);
        std::vector<Terminal> approaches, preferred;
        std::vector<int> order;
        float lowest = player.y;
        for (int i = 0; i < int(nodes.size()); ++i) {
            if ((i & 255) == 0) checkpoint();
            if (nodes[i].face.area) continue;
            lowest = std::min(lowest, nodes[i].center.y);
            const auto q = standing_point(i, airborne_target);
            const float local = distance(nodes[i].center, q);
            Terminal t;
            t.support = {q, i};
            t.contact = airborne_target;
            // Visibility is evaluated lazily for the selected approach. Its
            // absence cannot make an otherwise real platform inaccessible.
            t.cost = local + 4 * distance(q, airborne_target) + .5f * std::abs(q.y - airborne_target.y);
            approaches.push_back(t);
            if (body_touches(q, airborne_target)) {
                t.kind = Endpoint::touch;
                t.cost = local;
                preferred.push_back(t);
            }
            order.push_back(i);
        }
        if (approaches.empty()) {
            out.status = Status::no_target_surface;
            return out;
        }
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
            return distance(on_face(a, airborne_target), airborne_target) <
                   distance(on_face(b, airborne_target), airborne_target);
        });
        size_t tested = 0;
        // Candidate endpoints come from authored polygons in every direction and
        // at every height. The budget limits sampling work, not vertical range.
        for (int source : order) {
            checkpoint();
            if (tested >= options.target_flight_limit) break;
            std::vector<Point> launch_points{standing_point(source, airborne_target), nodes[source].center};
            auto boundary = boundary_points[source];
            std::stable_sort(boundary.begin(), boundary.end(), [&](Point a, Point b) {
                return distance(a, airborne_target) < distance(b, airborne_target);
            });
            for (size_t k = 0; k < std::min(size_t(2), boundary.size()); ++k) launch_points.push_back(boundary[k]);
            for (auto a : launch_points) {
                if (tested >= options.target_flight_limit) break;
                const float fall = a.y + movement.height + movement.body_height - airborne_target.y;
                if (fall < 0) continue;
                const float crossing = std::sqrt(2 * movement.height / movement.gravity) + movement.apex_time +
                                       movement.falling_time(fall);
                if (horizontal(a, airborne_target) > movement.reach(traversal::Gait::sprint, crossing) + movement.body_radius)
                    continue;
                const float h = horizontal(a, airborne_target);
                const auto direction = h > .001f ? mul(sub(airborne_target, a), 1.f / h) : Point{};
                const float reach = movement.reach(traversal::Gait::sprint, drop_time(std::max(0.f, a.y-lowest)));
                size_t landing_scanned = 0;
                for (int landing : order) {
                    if ((++landing_scanned & 255) == 0) checkpoint();
                    if (tested >= options.target_flight_limit) break;
                    if (horizontal(nodes[landing].center, a) > reach + horizontal(nodes[landing].center, on_face(landing, a))) continue;
                    const auto centre = nodes[landing].center;
                    float along = (centre.x-a.x)*direction.x + (centre.z-a.z)*direction.z;
                    auto projected = a;
                    projected.x += direction.x * std::max(h, along);
                    projected.z += direction.z * std::max(h, along);
                    for (Point b : {standing_point(landing, projected), standing_point(landing, airborne_target)}) {
                        if (tested >= options.target_flight_limit) break;
                        ++tested;
                        if ((tested & 63) == 0) checkpoint();
                        const float dy = b.y-a.y, d = horizontal(a,b);
                        if (dy > movement.height) continue;
                        float seconds = std::sqrt(2 * movement.height / movement.gravity) + movement.apex_time +
                                        movement.falling_time(movement.height-dy);
                        if (d > movement.reach(traversal::Gait::sprint, seconds)) continue;
                        const bool sprint = d > movement.reach(traversal::Gait::run, seconds);
                        const auto gait = sprint ? traversal::Gait::sprint : traversal::Gait::run;
                        // A collection transition must actually cross the original
                        // 3D point and end on a real support polygon.
                        bool touches = false;
                        Point contact{};
                        const int n = std::max(32, int(std::ceil(seconds / .02f)));
                        for (int k = 0; k <= n; ++k) {
                            auto p = flight_point(a, b, gait, seconds*k/n, seconds);
                            if (body_touches(p, airborne_target)) { touches=true; contact=p; break; }
                        }
                        if (!touches) continue;
                        Terminal t;
                        t.support = {a, source}; t.kind=Endpoint::flight; t.landing=landing;
                        t.touchdown=b; t.contact=contact; t.seconds=seconds; t.sprint=sprint;
                        t.cost=distance(nodes[source].center,a)+distance(a,b)+(dy < -.6f ? 25.f : 9.f);
                        preferred.push_back(t);
                    }
                }
            }
        }
        out.target_search_limited = tested >= options.target_flight_limit;
        auto solve = [&](std::vector<Terminal> pool) {
            terminals = std::move(pool);
            terminal_selected = -1;
            cached_goal = upper_goal = -1;
            Candidate virtual_goal;
            virtual_goal.face = target_set;
            auto result = mechanism_route(start, virtual_goal, out);
            if ((result.status == Status::ready || result.status == Status::arrived) && terminal_selected >= 0)
                result.target_visible = target_sight(terminals[terminal_selected].support.point);
            return result;
        };
        if (!preferred.empty()) {
            auto result = solve(std::move(preferred));
            if (result.status == Status::ready || result.status == Status::arrived) return result;
            if (result.error == "mechanism-search-limit") return result;
        }
        // Proximity comes before walking cost. Search successive 12 m bands
        // rather than letting a cheap route to a distant platform outweigh a
        // long but reachable route near the collectible. Bands cover the whole
        // scene in 3D; there is no fixed horizontal or vertical search cutoff.
        std::stable_sort(approaches.begin(), approaches.end(), [&](const auto &a, const auto &b) {
            return distance(a.support.point, airborne_target) < distance(b.support.point, airborne_target);
        });
        Route result=out;
        for (size_t first=0; first<approaches.size();) {
            checkpoint();
            const float radius=distance(approaches[first].support.point, airborne_target)+12.f;
            std::vector<Terminal> band;
            do {
                if ((first & 255)==0) checkpoint();
                auto t=approaches[first++];
                t.visible=target_sight(t.support.point);
                if (!t.visible) t.cost+=60.f;
                band.push_back(t);
            } while (first<approaches.size() && distance(approaches[first].support.point,airborne_target)<=radius);
            result=solve(std::move(band));
            if (result.status==Status::ready || result.status==Status::arrived ||
                result.error=="mechanism-search-limit") return result;
        }
        return result;
    }
    Route route(Point player, const TrackingTarget &t, int offset) {
        started = Clock::now();
        const auto fallback = progress.fallback;
        progress = {};
        stats = {};
        stats.phase = "search";
        progress.fallback = fallback;
        progress.backend = gpu ? "Vulkan compute" : "CPU";
        gpu_query_start = gpu ? gpu->stats() : GpuCollisionStats{};
        progress.target = t;
        progress.active = true;
        struct Finish {
            Impl &p;
            ~Finish() {
                p.defer_validation = false;
                p.collect_rays = nullptr;
                p.progress.active = false;
                try {
                    p.publish(true);
                } catch (...) { /* diagnostics must not mask cancellation */
                }
            }
        } finish{*this};
        Route out;
        out.target = t;
        out.origin = player;
        out.floor_selection = offset;
        if (t.status == TrackingStatus::none)
            return out;
        if (t.status != TrackingStatus::tracked) {
            out.status = t.status == TrackingStatus::pending ? Status::pending : Status::unavailable;
            return out;
        }
        if (scene.id != t.scene) {
            out.status = Status::other_scene;
            return out;
        }
        out.candidates = candidates(t);
        if (out.candidates.empty()) {
            if (!t.unresolved_height()) return airborne_route(player, std::move(out));
            out.status = Status::no_target_surface;
            return out;
        }
        int selected = -1;
        if (t.unresolved_height()) {
            int matches = 0;
            for (int i = 0; i < int(out.candidates.size()); ++i)
                if (out.candidates[i].matches_tier) {
                    selected = i;
                    ++matches;
                }
            if (matches != 1)
                selected = -1;
            // A sole surface with no usable floor metadata still requires explicit confirmation.
        } else {
            float best = INFINITY;
            for (int i = 0; i < int(out.candidates.size()); ++i) {
                float d = distance(out.candidates[i].point, {t.x, t.y, t.z});
                if (d < best) {
                    best = d;
                    selected = i;
                }
            }
        }
        if (t.unresolved_height() && offset >= 0)
            selected = std::clamp(offset, 0, int(out.candidates.size()) - 1);
        out.selected = selected;
        if (selected < 0) {
            out.status = Status::choose_floor;
            return out;
        }
        auto goal = out.candidates[selected];
        out.goal_face = goal.face;
        out.destination = goal.point;
        auto start = snap(player, .8f, .4f, .65f, bool(mechanism_snapshot));
        out.start_face = start.face;
        if (start.face < 0) {
            out.status = mechanism_snapshot ? Status::conditions_unconfirmed : Status::airborne;
            if (mechanism_snapshot)
                out.error = "current-support-unconfirmed";
            return out;
        }
        if (mechanism_snapshot)
            return mechanism_route(start, goal, std::move(out));
        for (;;) {
            checkpoint();
            defer_validation = options.lazy_validation;
            reverse(goal.face);
            if (!std::isfinite(distances[start.face])) {
                prepare_air();
                // Resolve authored dynamic bridge gaps and shores first. This uses
                // the exact same movement/collision predicate as the full air pass.
                if (!bridge_air_built) {
                    if (!bridges.empty())
                        build_air(true);
                    bridge_air_built = true;
                    cached_goal = -1;
                    reverse(goal.face);
                }
                if (!std::isfinite(distances[start.face]))
                    build_upper_approaches(start.face, goal.face, 64, 4096);
            }
            if (!std::isfinite(distances[start.face]) && !air_built) {
                air_built = build_air(false, start.face, goal.face);
                cached_goal = -1;
                reverse(goal.face);
            }
            if (!std::isfinite(distances[start.face])) {
                build_upper_approaches(start.face, goal.face);
            }
            defer_validation = false;
            if (!std::isfinite(distances[start.face]) || validate_path(start.face, goal.face))
                break;
        }
        if (!std::isfinite(distances[start.face])) {
            // Preserve a useful, explicitly incomplete final leg. Never draw an
            // invented connection from the player to an unreachable upper platform.
            for (;;) {
                float best = INFINITY;
                out.approach_face = -1;
                for (int i = 0; i < int(nodes.size()); ++i) {
                    if (!std::isfinite(distances[i]) || nodes[i].center.y < goal.point.y + movement.height)
                        continue;
                    float score = distance(player, nodes[i].center) + distances[i] * .2f;
                    if (score < best) {
                        best = score;
                        out.approach_face = i;
                        out.approach = nodes[i].center;
                    }
                }
                if (out.approach_face < 0) {
                    out.status = Status::no_route;
                    out.error = "disconnected";
                    return out;
                }
                if (validate_path(out.approach_face, goal.face))
                    break;
            }
            start.face = out.approach_face;
            start.point = out.approach;
            out.error = "upper-approach-unconnected";
        }
        auto append = [&](Point a, Point b, Action action, bool check = false, bool sprint = false,
                          std::uint64_t device = 0) {
            if (distance(a, b) < .01f)
                return;
            out.distance += distance(a, b);
            out.needs_check |= check;
            out.segments.push_back({a, b, action, check, sprint, device});
        };
        bool blocked_walk = false;
        auto walk = [&](int face, Point a, Point b, bool check = false) {
            int bridge = nodes[face].bridge;
            int n = std::max(1, int(distance(a, b) / .8f));
            Point prev = a;
            for (int j = 1; j <= n; ++j) {
                auto p = on_face(face, mix(a, b, j / float(n)));
                int w = wall(prev, p);
                blocked_walk |= w == 2;
                append(prev, p, bridge >= 0 ? Action::bridge : Action::walk,
                       check || w == 1 || nodes[face].auxiliary, false,
                       bridge >= 0 ? bridges[bridge].device : 0);
                prev = p;
            }
        };
        int node = start.face;
        Point p = start.point;
        for (size_t hops = 0; node != goal.face && hops < nodes.size(); ++hops) {
            int id = next[node];
            if (id < 0)
                break;
            auto &e = edges[id];
            // Both portals lie in this convex polygon. Connect them directly and restore detail height.
            if (wall(p, e.a) == 2) {
                walk(node, p, nodes[node].center, e.check);
                walk(node, nodes[node].center, e.a, e.check);
            } else
                walk(node, p, e.a, e.check);
            append(e.a, e.b, e.action, e.check, e.sprint, e.device);
            node = e.to;
            p = e.b;
        }
        if (node != goal.face) {
            out.segments.clear();
            out.distance = 0;
            out.status = Status::no_route;
            out.error = "reconstruction";
            return out;
        }
        walk(node, p, goal.point);
        if (blocked_walk) {
            out.segments.clear();
            out.distance = 0;
            out.status = Status::no_route;
            out.error = "blocked-walk";
            return out;
        }
        out.status = out.approach_face >= 0                 ? Status::approach_only
                     : distance(player, goal.point) < 1.25f ? Status::arrived
                                                            : Status::ready;
        return out;
    }
};
Planner::Planner(const Scene &s, const assets::Cancel &cancel, Options options, ProgressSink sink)
    : impl(std::make_unique<Impl>(s, cancel, options, std::move(sink))) {}
Planner::~Planner() = default;
void Planner::set_cancel(assets::Cancel c) {
    impl->cancel = std::move(c);
}
void Planner::set_progress(ProgressSink sink) {
    impl->sink = std::move(sink);
}
void Planner::set_mechanisms(std::shared_ptr<const mechanisms::Snapshot> snapshot) {
    impl->set_mechanisms(std::move(snapshot));
}
Route Planner::route(Point p, const TrackingTarget &t, int offset) {
    return impl->route(p, t, offset);
}
size_t Planner::node_count() const {
    return impl->nodes.size();
}
size_t Planner::edge_count() const {
    return impl->edges.size();
}
assets::Json Planner::debug_drop(Point from, Point to) {
    impl->prepare_air();
    auto source = impl->snap(from, .1f, .4f, .4f);
    auto accepted = source.face >= 0 ? impl->descending_jump(source.face, from, to) : std::nullopt;
    return {{"source_face", source.face}, {"accepted", bool(accepted)}, {"sprint", accepted.value_or(false)}};
}
assets::Json Planner::debug_graph() const {
    auto out = assets::Json{{"nodes", assets::Json::array()}, {"edges", assets::Json::array()}};
    for (const auto &n : impl->nodes)
        out["nodes"].push_back({n.center.x, n.center.y, n.center.z, n.face.area});
    for (const auto &e : impl->edges)
        out["edges"].push_back({e.from, e.to, int(e.action), e.device});
    return out;
}
assets::Json Planner::debug_stats() const {
    const auto &s = impl->stats;
    auto out = assets::Json{{"phase", s.phase},
                            {"upper_pairs", s.upper_pairs},
                            {"air_pairs", s.air_pairs},
                            {"descending_calls", s.descending_calls},
                            {"flight_calls", s.flight_calls},
                            {"flight_steps", s.flight_steps},
                            {"runup_calls", s.runup_calls},
                            {"body_calls", s.body_calls},
                            {"solid_broadphase_hits", s.solid_broadphase_hits},
                            {"deck_broadphase_hits", s.deck_broadphase_hits},
                            {"pose_cache_size", impl->launch_clear_cache.size()}};
    out["progress"] = progress_json(impl->progress);
    auto allocated=[](const auto &values) { return values.capacity()*sizeof(values[0]); };
    std::size_t graph=allocated(impl->nodes)+allocated(impl->edges)+allocated(impl->bridges)+
        allocated(impl->distances)+allocated(impl->next)+allocated(impl->air_launches)+
        allocated(impl->air_order)+allocated(impl->boundary_points)+allocated(impl->walk_component)+allocated(impl->static_walk_component)+
        (impl->upper_checked.capacity()+7)/8;
    for(const auto &n:impl->nodes) graph+=allocated(n.triangles)+allocated(n.out)+allocated(n.in);
    for(const auto &v:impl->boundary_points) graph+=allocated(v);
    for(const auto &[key,v]:impl->cells) graph+=allocated(v);
    for(const auto &[key,v]:impl->launches) graph+=allocated(v);
    const auto &scene=impl->scene;
    std::size_t scene_bytes=allocated(scene.faces)+allocated(scene.triangles)+allocated(scene.owners);
    out["memory"]={{"graph_vector_bytes",graph},
        {"lookup_map_entries",impl->cells.size()+impl->launches.size()+impl->launch_clear_cache.size()},
        {"scene_navigation_array_bytes",scene_bytes},
        {"navigation_decks_bvh_bytes",impl->decks?impl->decks->storage_bytes():0},
        {"static_collision_bvh_bytes",scene.surfaces&&scene.surfaces->obstacles?scene.surfaces->obstacles->terrain.storage_bytes():0},
        {"support_bvh_bytes",scene.surfaces?scene.surfaces->terrain.storage_bytes():0}};
    if (impl->gpu) {
        const auto &g = impl->gpu->stats();
        out["gpu"] = {{"device", g.device}, {"bytes", g.bytes}, {"max_batch_ms", g.max_batch_ms}};
    }
    return out;
}
int select_layer(const Route &r, int direction) {
    if (r.candidates.empty() || !direction)
        return r.selected;
    int base = r.selected;
    if (base < 0) {
        int insertion = direction > 0 ? 0 : int(r.candidates.size());
        if (r.target.tier_index > 0) {
            insertion = int(r.candidates.size());
            for (int i = 0; i < int(r.candidates.size()); ++i)
                if (r.candidates[i].tier_index >= r.target.tier_index) {
                    insertion = i;
                    break;
                }
        }
        base = insertion - (direction > 0 ? 1 : 0);
    }
    return std::clamp(base + (direction > 0 ? 1 : -1), 0, int(r.candidates.size()) - 1);
}
const char *action_name(Action a) {
    switch (a) {
    case Action::walk:
        return "步行";
    case Action::jump:
        return "跳跃";
    case Action::drop:
        return "向下跳落";
    case Action::lift:
        return "电梯";
    case Action::rope:
        return "绳梯";
    case Action::platform:
        return "移动平台";
    case Action::assisted:
        return "装置借力";
    case Action::bridge:
        return "彩虹桥（需触发）";
    case Action::activate:
        return "操作开关后继续";
    }
    return "";
}
} // namespace endfield_map::navigation
