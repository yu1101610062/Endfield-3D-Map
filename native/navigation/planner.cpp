#include "planner.hpp"
#include "gpu_collision.hpp"
#include "candidate_filter.hpp"
#include "gates.hpp"
#include "route_state.hpp"
#include "assets/supports.hpp"
#include "mechanisms/active_supports.hpp"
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
// Same conservative step limit used by authored navigation tile portals.
constexpr float walk_step_height = .39f;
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
        std::vector<std::uint64_t> gates;
    };
    struct Node {
        assets::NavigationFace face;
        Point center;
        std::vector<unsigned> triangles;
        std::vector<int> out, in;
        bool auxiliary = false;
        int bridge = -1;
        int split_parent = -1;
        std::vector<std::uint64_t> gates;
        int support = -1;
        Point support_offset{};
        int conditional_solid = -1;
    };
    struct Bridge {
        int begin, end;
        Point snap_extent;
        std::uint64_t device;
        int platform_link = -1, platform_stop = -1;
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
    static constexpr int approach_set = -3;
    std::vector<int> approach_goals;
    std::vector<Terminal> terminals;
    int terminal_selected = -1;
    Point airborne_target{};
    struct Statistics {
        const char *phase = "idle";
        std::uint64_t upper_pairs = 0, air_pairs = 0, descending_calls = 0, flight_calls = 0,
                      flight_steps = 0, runup_calls = 0, body_calls = 0, solid_broadphase_hits = 0,
                      deck_broadphase_hits = 0, reverse_searches = 0, broadphase_passed = 0;
        size_t candidate_workers = 1;
    };
    mutable Statistics stats;
    Options options;
    CandidateFilter candidate_filter;
    ProgressSink sink;
    mutable Progress progress;
    using Clock = std::chrono::steady_clock;
    Clock::time_point started = Clock::now();
    mutable Clock::time_point last_progress{};
    bool defer_validation = false, gpu_attempted = false;
    std::unique_ptr<GpuCollision> gpu;
    GpuCollisionStats gpu_query_start;
    mutable std::vector<CollisionRay> *collect_rays = nullptr;
    const Scene &source_scene;
    Scene scene;
    std::vector<std::uint64_t> active_support_ids, face_support_ids;
    std::vector<int> face_support_indices;
    std::vector<assets::SupportFootprintIndex> support_footprints;
    std::set<int> static_floor_supports;
    std::vector<auto_camera::Terrain> conditional_solids;
    assets::Cancel cancel;
    std::vector<Node> nodes;
    // Centres stop moving after refinement; their physical standing proof is
    // shared by every adjacent step, never by another scene/state rebuild.
    mutable std::vector<signed char> standing_centres;
    std::vector<Bridge> bridges;
    std::map<int, std::vector<int>> split_nodes;
    struct Gate {
        std::uint64_t id;
        assets::DoorVolume box;
        std::array<GatePlane, 6> planes;
        Point low, high;
        bool overlaps(Point a, Point b, float rise = 0) const {
            return std::max(a.x, b.x) >= low.x && std::min(a.x, b.x) <= high.x &&
                   std::max(a.z, b.z) >= low.z && std::min(a.z, b.z) <= high.z &&
                   std::max(a.y, b.y) + rise >= low.y && std::min(a.y, b.y) <= high.y;
        }
    };
    std::vector<Gate> gates;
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
    bool permit_unknown = false;
    static std::vector<std::uint64_t> active_supports(const Scene &s,
                                                     const mechanisms::Snapshot *snapshot) {
        return mechanisms::active_support_ids(s.id, s.generation, s.supports, snapshot);
    }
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
        if (permit_unknown && mechanism_context &&
            (it == mechanism_states.end() ||
             (it->second.availability == mechanisms::Availability::unknown && !it->second.manual_puzzle)))
            return true;
        if (it == mechanism_states.end())
            return false;
        return it->second.availability == mechanisms::Availability::open ||
               ((it->second.availability == mechanisms::Availability::closed ||
                 (it->second.manual_puzzle && it->second.availability == mechanisms::Availability::unknown)) &&
                (it->second.permanent_unlock || it->second.manual_puzzle) &&
                std::binary_search(unlocked.begin(), unlocked.end(), id));
    }
    bool node_open(int node, const Unlocks &unlocked) const {
        return (nodes[node].bridge < 0 || device_open(bridges[nodes[node].bridge].device, unlocked)) &&
               gates_open(nodes[node].gates, unlocked);
    }
    bool edge_open(const Edge &edge, const Unlocks &unlocked) const {
        if (mechanism_snapshot && edge.action == Action::lift) {
            const auto state = mechanism_states.find(edge.device);
            if (!(permit_unknown && mechanism_context && unknown_device(edge.device)) &&
                (state == mechanism_states.end() || !mechanisms::stops_open(state->second, edge.stops)))
                return false;
        }
        // A jump between two distinct dynamic decks requires BOTH decks, even
        // though its historical display device field names only one of them.
        return edge.validation != 2 && gates_open(edge.gates, unlocked) &&
               device_open(edge.device, unlocked) && node_open(edge.from, unlocked) &&
               node_open(edge.to, unlocked);
    }
    std::vector<std::uint64_t> gate_dependencies(Point a, Point b) const {
        std::vector<std::uint64_t> out;
        for (const auto &g : gates)
            if (g.overlaps(a, b) && crosses_gate(g.planes, a, b))
                out.push_back(g.id);
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }
    bool gates_open(const std::vector<std::uint64_t> &ids, const Unlocks &unlocked) const {
        return std::all_of(ids.begin(), ids.end(), [&](auto id) { return device_open(id, unlocked); });
    }
    std::vector<std::uint64_t> path_gates(Point a, Point b, Action action, bool sprint,
                                          float known_seconds = -1) const {
        if (gates.empty())
            return {};
        if (action != Action::jump && action != Action::drop)
            return gate_dependencies(a, b);
        std::vector<const Gate *> candidates;
        for (const auto &g : gates) {
            if (!g.overlaps(a, b, movement.height))
                continue;
            candidates.push_back(&g);
        }
        std::vector<std::uint64_t> runup;
        float run_gap = horizontal(a, b);
        if (run_gap > .001f) {
            Point back = add(
                a, mul(sub(a, b),
                       movement.runup(sprint ? traversal::Gait::sprint : traversal::Gait::run) / run_gap));
            back.y = a.y;
            runup = gate_dependencies(back, a);
        }
        if (candidates.empty())
            return runup;
        Edge e{};
        e.a = a;
        e.b = b;
        e.action = action;
        float seconds = known_seconds > 0 ? known_seconds : flight_seconds(e);
        std::vector<std::uint64_t> out = std::move(runup);
        Point previous = a;
        if (seconds <= 0) {
            auto straight = gate_dependencies(a, b);
            out.insert(out.end(), straight.begin(), straight.end());
            std::sort(out.begin(), out.end());
            out.erase(std::unique(out.begin(), out.end()), out.end());
            return out;
        }
        int steps = std::max(24, int(std::ceil(seconds / .04f)));
        for (int i = 1; i <= steps; ++i) {
            auto p = flight_point(a, b, sprint ? traversal::Gait::sprint : traversal::Gait::run,
                                  seconds * i / steps, seconds);
            for (auto g : candidates)
                if (crosses_gate(g->planes, previous, p))
                    out.push_back(g->id);
            previous = p;
        }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }
    void split_door_faces() {
        for (const auto &link : scene.connections)
            if (link.kind == "door") {
                assets::require(link.source && !link.blockers.empty() && link.blockers.size() <= 128,
                                "Invalid door blockers");
                for (const auto &box : link.blockers) {
                    assets::require(finite(box.center), "Invalid door center");
                    for (auto axis : box.axes)
                        assets::require(finite(axis) && distance(axis, {}) > .0001f &&
                                            distance(axis, {}) < 500,
                                        "Invalid door extent");
                    for (int i = 0; i < 3; ++i)
                        for (int j = i + 1; j < 3; ++j)
                            assets::require(std::abs(gate_dot(box.axes[i], box.axes[j])) <
                                                .001f * distance(box.axes[i], {}) * distance(box.axes[j], {}),
                                            "Nonorthogonal door axes");
                    Gate gate{link.source, box,
                              gate_planes(box, movement.body_radius + .03f, movement.body_height)};
                    Point extent{};
                    for (int k = 0; k < 3; ++k) {
                        float e = (gate.planes[k * 2].offset + gate.planes[k * 2 + 1].offset) * .5f;
                        auto n = gate.planes[k * 2].normal;
                        extent = add(extent, {std::abs(n.x) * e, std::abs(n.y) * e, std::abs(n.z) * e});
                    }
                    auto center = sub(box.center, {0, movement.body_height * .5f, 0});
                    gate.low = sub(center, extent);
                    gate.high = add(center, extent);
                    gates.push_back(std::move(gate));
                }
            }
        if (gates.empty())
            return;
        for (int original = 0; original < int(scene.faces.size()); ++original) {
            if ((original & 511) == 0)
                checkpoint();
            auto base = nodes[original];
            if (base.face.area)
                continue;
            std::vector<std::vector<Point>> polygons{
                {base.face.points.begin(), base.face.points.begin() + base.face.count}};
            bool changed = false;
            for (const auto &g : gates) {
                const auto &planes = g.planes;
                std::vector<std::vector<Point>> next;
                for (const auto &poly : polygons) {
                    // Split only a face with a real overlap, not all faces along an infinite plane.
                    auto intersection = poly;
                    for (auto plane : planes)
                        intersection = split_gate_polygon(intersection, plane).first;
                    if (intersection.size() < 3) {
                        next.push_back(poly);
                        continue;
                    }
                    auto inside = poly;
                    for (auto plane : planes) {
                        bool plus = false, minus = false;
                        for (auto p : inside) {
                            float d = gate_dot(plane.normal, p) - plane.offset;
                            plus |= d > .0001f;
                            minus |= d < -.0001f;
                        }
                        if (!plus || !minus)
                            continue;
                        auto [a, b] = split_gate_polygon(inside, plane);
                        if (a.size() >= 3 && b.size() >= 3) {
                            next.push_back(std::move(b));
                            inside = std::move(a);
                            changed = true;
                        } else if (a.size() >= 3)
                            inside = std::move(a);
                        else {
                            inside = std::move(b);
                            break;
                        }
                    }
                    if (inside.size() >= 3)
                        next.push_back(std::move(inside));
                }
                polygons = std::move(next);
                assets::require(polygons.size() <= 4096, "Door navigation subdivision limit");
            }
            if (!changed)
                continue;
            auto &ids = split_nodes[original];
            auto add_polygon = [&](const std::vector<Point> &poly) {
                Node n = base;
                n.face = {};
                n.face.count = unsigned(poly.size());
                n.split_parent = original;
                n.center = {};
                for (unsigned j = 0; j < n.face.count; ++j) {
                    n.face.points[j] = poly[j];
                    n.center = add(n.center, poly[j]);
                }
                n.center = mul(n.center, 1.f / n.face.count);
                // Preserve authored external tile rim tags; new internal portals are matched below.
                for (unsigned j = 0; j < n.face.count; ++j)
                    for (unsigned k = 0; k < base.face.count; ++k) {
                        if (base.face.neighbours[k] >= -1)
                            continue;
                        auto a = base.face.points[k], b = base.face.points[(k + 1) % base.face.count];
                        auto near = [&](Point p) {
                            auto q = project(p, a, b, b);
                            return horizontal(q, p) < .002f;
                        };
                        if (near(poly[j]) && near(poly[(j + 1) % poly.size()]))
                            n.face.neighbours[j] = base.face.neighbours[k];
                    }
                int index = ids.empty() ? original : int(nodes.size());
                ids.push_back(index);
                if (index == original)
                    nodes[index] = std::move(n);
                else
                    nodes.push_back(std::move(n));
            };
            for (const auto &poly : polygons) {
                double area = 0;
                for (size_t k = 0; k < poly.size(); ++k)
                    area += double(poly[k].x - poly[0].x) * (poly[(k + 1) % poly.size()].z - poly[0].z) -
                            double(poly[k].z - poly[0].z) * (poly[(k + 1) % poly.size()].x - poly[0].x);
                if (std::abs(area) < .00001f)
                    continue;
                if (poly.size() <= 6)
                    add_polygon(poly);
                else
                    for (size_t k = 2; k < poly.size(); ++k)
                        add_polygon({poly[0], poly[k - 1], poly[k]});
            }
            if(ids.empty() && base.support>=0) {
                double area=0;
                for(unsigned k=1;k+1<base.face.count;++k) {
                    const auto a=base.face.points[0],b=base.face.points[k],c=base.face.points[k+1];
                    area+=std::abs(double(b.x-a.x)*(c.z-a.z)-double(b.z-a.z)*(c.x-a.x))*.5;
                }
                if(area<.001) {
                    // Sub-millimetre clipping remnants can all disappear at
                    // the gate splitter's precision threshold. Block that tiny
                    // graph face; never crash the whole scene or skip its gate.
                    nodes[original].face.area=1;nodes[original].face.neighbours.fill(-1);
                    split_nodes.erase(original);continue;
                }
            }
            assets::require(!ids.empty(), "Empty door navigation subdivision");
        }
    }
    void connect_split_faces() {
        auto connect = [&](int u, int v) {
            if (u == v || nodes[u].face.area || nodes[v].face.area)
                return;
            const auto &a = nodes[u].face, &b = nodes[v].face;
            for (unsigned i = 0; i < a.count; ++i)
                for (unsigned j = 0; j < b.count; ++j) {
                    auto x = a.points[i], y = a.points[(i + 1) % a.count], p = b.points[j],
                         q = b.points[(j + 1) % b.count];
                    auto delta = sub(y, x);
                    float len = horizontal(x, y);
                    if (len < .001f)
                        continue;
                    auto along = [&](Point z) {
                        return ((z.x - x.x) * delta.x + (z.z - x.z) * delta.z) / len;
                    };
                    auto off = [&](Point z) {
                        return std::abs((z.x - x.x) * delta.z - (z.z - x.z) * delta.x) / len;
                    };
                    if (off(p) > .003f || off(q) > .003f)
                        continue;
                    float lo = std::max(0.f, std::min(along(p), along(q))),
                          hi = std::min(len, std::max(along(p), along(q)));
                    if (hi - lo < .005f)
                        continue;
                    auto middle = mix(x, y, (lo + hi) * .5f / len), aa = on_face(u, middle),
                         bb = on_face(v, middle);
                    if (std::abs(aa.y - bb.y) > .39f)
                        continue;
                    edge(u, v, aa, bb, Action::walk);
                    edge(v, u, bb, aa, Action::walk);
                }
        };
        for (const auto &[parent, parts] : split_nodes) {
            for (size_t i = 0; i < parts.size(); ++i)
                for (size_t j = i + 1; j < parts.size(); ++j)
                    connect(parts[i], parts[j]);
            const auto &original = scene.faces[parent];
            for (unsigned k = 0; k < original.count; ++k) {
                int other = original.neighbours[k];
                if (other < 0)
                    continue;
                const auto &neighbour = scene.faces.at(other);
                if (std::find(neighbour.neighbours.begin(), neighbour.neighbours.begin() + neighbour.count,
                              parent) == neighbour.neighbours.begin() + neighbour.count)
                    continue;
                if (auto it = split_nodes.find(other); it != split_nodes.end()) {
                    if (other < parent)
                        continue;
                    for (int a : parts)
                        for (int b : it->second)
                            connect(a, b);
                } else
                    for (int a : parts)
                        connect(a, other);
            }
        }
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
        progress.candidate_workers = stats.candidate_workers;
        progress.broadphase_passed = stats.broadphase_passed;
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
    void sample_platform_poses(assets::Connection &link) {
        if(link.kind!="platform" || link.platform_decks.empty())return;
        // A callable platform must first be summoned at an authored dock.
        // Intermediate timed poses are not independently callable stops.
        if(link.platform_motion=="callable_waypoints")return;
        const auto original_count=link.points.size();
        assets::require(link.platform_decks.size()==original_count,"Platform stop/deck count mismatch");
        const auto original_legs=link.platform_legs;
        std::map<std::pair<int,int>,std::vector<int>> samples;
        std::vector<std::array<int,2>> legs;
        for(auto leg:original_legs) {
            assets::require(leg[0]>=0 && leg[1]>=0 && leg[0]<int(original_count) &&
                leg[1]<int(original_count) && leg[0]!=leg[1],"Invalid platform leg");
            const auto key=std::minmax(leg[0],leg[1]);
            auto [it,created]=samples.try_emplace({key.first,key.second});
            if(created) {
                const int a=key.first,b=key.second;
                const auto from=link.points[a],to=link.points[b],delta=sub(to,from);
                const auto &first=link.platform_decks[a],&last=link.platform_decks[b];
                bool rigid=first.size()==last.size() && !first.empty();
                if(rigid) for(size_t f=0;f<first.size();++f) {
                    rigid &= first[f].count==last[f].count;
                    for(unsigned k=0;k<first[f].count && rigid;++k)
                        rigid &= distance(add(first[f].points[k],delta),last[f].points[k])<.02f;
                }
                const float length=distance(from,to);
                if(!rigid || !std::isfinite(length) || length>1024) {
                    link.points.clear();link.platform_decks.clear();link.platform_legs.clear();return;
                }
                const int count=std::max(1,int(std::ceil(length)));
                if(link.points.size()+count-1>1024 || (link.points.size()+count-1)*first.size()>131072) {
                    link.points.clear();link.platform_decks.clear();link.platform_legs.clear();return;
                }
                // Stops alone can miss a ledge passed midway through a ride.
                // These are possible timed poses, not simultaneously present
                // surfaces; only authored ride directions join their copies.
                it->second.push_back(a);
                for(int step=1;step<count;++step) {
                    checkpoint();
                    const auto point=mix(from,to,float(step)/count);
                    auto deck=link.platform_decks[a];const auto offset=sub(point,from);
                    for(auto &f:deck)for(unsigned k=0;k<f.count;++k)f.points[k]=add(f.points[k],offset);
                    it->second.push_back(int(link.points.size()));
                    link.points.push_back(point);link.platform_decks.push_back(std::move(deck));
                }
                it->second.push_back(b);
            }
            const auto &path=it->second;
            for(size_t i=1;i<path.size();++i)
                legs.push_back(leg[0]==key.first?std::array{path[i-1],path[i]}:std::array{path[i],path[i-1]});
        }
        link.platform_legs=std::move(legs);
    }
    explicit Impl(const Scene &original, assets::Cancel c, Options o, ProgressSink callback,
                  std::shared_ptr<const mechanisms::Snapshot> snapshot = {})
        : options(o), candidate_filter(o.candidate_threads), sink(std::move(callback)), source_scene(original), cancel(std::move(c)) {
        // Keep authored patches separate from permanent navigation. Only a
        // positively observed load predicate contributes geometry or collision.
        scene.id=original.id; scene.generation=original.generation; scene.revision=original.revision;
        scene.faces=original.faces; scene.triangles=original.triangles; scene.owners=original.owners;
        scene.connections=original.connections; scene.floors=original.floors; scene.surfaces=original.surfaces;
        for(auto &link:scene.connections)sample_platform_poses(link);
        active_support_ids=active_supports(original,snapshot.get());
        face_support_ids.resize(scene.faces.size());
        face_support_indices.resize(scene.faces.size(),-1);
        std::vector<assets::Vertex> support_collision;
        for (const auto &patch : original.supports) {
            if (!std::binary_search(active_support_ids.begin(),active_support_ids.end(),patch.id)) continue;
            checkpoint();
            const auto support=int(support_footprints.size());
            if(patch.provenance.value("source","")=="authored-static-base-partition")
                static_floor_supports.insert(support);
            support_footprints.emplace_back(patch.collision,cancel);
            const auto begin=int(scene.faces.size());
            for (auto f : patch.faces) {
                for (unsigned k=0;k<f.count;++k) if(f.neighbours[k]>=0) {
                    assets::require(f.neighbours[k]<int(patch.faces.size()),"Invalid support adjacency");
                    f.neighbours[k]+=begin;
                }
                const auto id=unsigned(scene.faces.size());
                for (unsigned k=2;k<f.count;++k) {
                    scene.owners.push_back(id);
                    for (auto p : {f.points[0],f.points[k-1],f.points[k]}) scene.triangles.push_back(p);
                }
                scene.faces.push_back(f); face_support_ids.push_back(patch.id);
                face_support_indices.push_back(support);
            }
            for (auto p : patch.collision) support_collision.push_back({p,0});
        }
        const auto &s=scene;
        set_mechanisms(std::move(snapshot));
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
            nodes.back().support=face_support_indices[nodes.size()-1];
        }
        for (unsigned i = 0; i < s.owners.size(); ++i) {
            assets::require(s.owners[i] < nodes.size(), "Invalid navigation owner");
            for (unsigned j = 0; j < 3; ++j) {
                assets::require(finite(s.triangles[i * 3 + j]), "Invalid navigation detail");
                highest = std::max(highest, s.triangles[i * 3 + j].y);
            }
            nodes[s.owners[i]].triangles.push_back(i);
        }
        split_door_faces();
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
        auto append_deck=[&](const assets::Connection &link,const std::vector<assets::NavigationFace> &deck,
                             int platform_link=-1,int platform_stop=-1,int support=-1,int solid=-1) {
            if(deck.empty())return;
            checkpoint();
            assets::require(finite(link.snap_extent) && link.snap_extent.x >= 0 && link.snap_extent.y >= 0 &&
                                link.snap_extent.z >= 0,
                            "Invalid bridge snap extent");
            int first = int(nodes.size()), index = int(bridges.size());
            for (auto f : deck) {
                assets::require(f.count >= 3 && f.count <= 6 && f.area < 32, "Invalid bridge face");
                Point center{};
                for (unsigned i = 0; i < f.count; ++i) {
                    assets::require(finite(f.points[i]), "Invalid bridge coordinate");
                    center = add(center, f.points[i]);
                    highest = std::max(highest, f.points[i].y);
                    if (f.neighbours[i] >= 0) {
                        assets::require(f.neighbours[i] < int(deck.size()), "Invalid bridge adjacency");
                        f.neighbours[i] += first;
                    }
                }
                nodes.push_back({f, mul(center, 1.f / f.count), {}, {}, {}, true, index});
                nodes.back().support=support;
                nodes.back().conditional_solid=solid;
                if(platform_stop>=0)nodes.back().support_offset=sub(link.points[platform_stop],link.points[0]);
            }
            bridges.push_back({first, int(nodes.size()), link.snap_extent, link.source,platform_link,platform_stop});
        };
        for(size_t index=0;index<s.connections.size();++index) {
            const auto &link=s.connections[index];
            if(link.kind=="bridge") {
                int support=-1,solid=-1;
                if(!link.deck_collision.empty()) {
                    support=int(support_footprints.size());support_footprints.emplace_back(link.deck_collision,cancel);
                    std::vector<assets::Vertex> collision;collision.reserve(link.deck_collision.size());
                    for(auto p:link.deck_collision)collision.push_back({p,0});
                    solid=int(conditional_solids.size());conditional_solids.emplace_back(collision);
                }
                append_deck(link,link.deck,-1,-1,support,solid);
            }
            else if(link.kind=="platform" && !link.platform_decks.empty() && !link.platform_legs.empty()) {
                assets::require(link.platform_decks.size()==link.points.size(),"Platform stop/deck count mismatch");
                int support=-1,solid=-1;
                if(!link.platform_collision.empty()) {
                    support=int(support_footprints.size());
                    support_footprints.emplace_back(link.platform_collision,cancel);
                    std::vector<assets::Vertex> collision;
                    collision.reserve(link.platform_collision.size());
                    for(auto p:link.platform_collision)collision.push_back({p,0});
                    solid=int(conditional_solids.size());conditional_solids.emplace_back(collision);
                }
                // Each pose is a possible future boarding surface of this
                // device, never permanent ground. Riding legs join the poses.
                for(size_t stop=0;stop<link.platform_decks.size();++stop)
                    append_deck(link,link.platform_decks[stop],int(index),int(stop),support,solid);
            }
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
            n.gates = gate_dependencies(n.center, n.center);
            const auto source=n.split_parent>=0 ? n.split_parent : i;
            if (source<int(face_support_ids.size()) && face_support_ids[source])
                n.gates.push_back(face_support_ids[source]);
        }
        std::vector<assets::Vertex> vertices;
        vertices.reserve(s.triangles.size());
        std::vector<bool> copied_detail_triangles(s.triangles.size() / 3);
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
                    if (!copied_detail_triangles[t]) {
                        copied_detail_triangles[t] = true;
                        for (unsigned k = 0; k < 3; ++k)
                            vertices.push_back({s.triangles[t * 3 + k], 0});
                    }
        }
        vertices.insert(vertices.end(),support_collision.begin(),support_collision.end());
        stats.phase = "index_collision"; publish(true);
        decks = std::make_unique<auto_camera::Terrain>(vertices);
        checkpoint();
        stats.phase = "index_standing"; publish(true);
        refine_support_centres();
        standing_centres.assign(nodes.size(), -1);
        stats.phase = "index_walk"; publish(true);
        build_walk();
        stats.phase = "index_supports"; publish(true);
        build_support_walk();
        stats.phase = "index_devices"; publish(true);
        connect_split_faces();
        build_bridge_access();
        build_devices();
        progress.active = false;
        publish(true);
    }
    Point on_face(int i, Point p) const {
        auto &n = nodes[i];
        if (n.split_parent >= 0) {
            Point closest = n.center;
            float gap = INFINITY;
            for (unsigned j = 2; j < n.face.count; ++j) {
                auto q = project(p, n.face.points[0], n.face.points[j - 1], n.face.points[j]);
                if (horizontal(q, p) < gap) {
                    gap = horizontal(q, p);
                    closest = q;
                }
            }
            p = closest;
        }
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
            if(!support_clear(i,q)) continue;
            score = d;
            best.point = q;
            best.face = i;
        }
        return best;
    }
    bool support_clear(int node,Point feet) const {
        const auto &n=nodes[node];
        const bool centre = feet.x==n.center.x && feet.y==n.center.y && feet.z==n.center.z &&
                            size_t(node)<standing_centres.size();
        if(centre && standing_centres[node]>=0)return standing_centres[node]!=0;
        const bool clear = (n.support<0 || support_footprints[n.support].contains(sub(feet,n.support_offset),movement.body_radius) ||
                support_footprints[n.support].contains_steps(sub(feet,n.support_offset),movement.body_radius,walk_step_height)) &&
               conditional_body_clear(node,feet,feet);
        if(centre)standing_centres[node]=clear?1:0;
        return clear;
    }
    void refine_support_centres() {
        for(int i=0;i<int(nodes.size());++i) {
            auto &n=nodes[i];
            if ((i & 127) == 0) checkpoint();
            // Moving decks preserve identical local standing points across
            // poses; their correspondence must not depend on nearby obstacles.
            if(n.support<0 || n.bridge>=0 || (support_clear(i,n.center) && body_clear(n.center,n.center)))continue;
            const auto original=n.center;
            float best=INFINITY;
            for(unsigned e=0;e<n.face.count;++e) {
                const auto middle=mix(n.face.points[e],n.face.points[(e+1)%n.face.count],.5f);
                for(auto anchor:{middle,n.face.points[e]})for(float t:{.25f,.5f,.75f,1.f}) {
                    const auto candidate=on_face(i,mix(original,anchor,t));
                    const auto d=distance(original,candidate);
                    if(d<best && support_clear(i,candidate) && body_clear(candidate,candidate)) {
                        n.center=candidate;best=d;
                    }
                }
            }
        }
    }
    std::optional<std::pair<double,double>> face_segment_interval(int i,Point a,Point b) const {
        const auto &f=nodes[i].face;
        auto cross=[](Point p,Point q,Point r) {
            return double(q.x-p.x)*(r.z-p.z)-double(q.z-p.z)*(r.x-p.x);
        };
        double area=0;
        for(unsigned k=1;k+1<f.count;++k)area+=cross(f.points[0],f.points[k],f.points[k+1]);
        if(std::abs(area)<1e-8)return {};
        const double sign=area>0?1:-1;
        double lo=0,hi=1;
        for(unsigned k=0;k<f.count && lo<=hi;++k) {
            const auto p=f.points[k],q=f.points[(k+1)%f.count];
            const double x=sign*cross(p,q,a),d=sign*(cross(p,q,b)-cross(p,q,a));
            if(std::abs(d)<1e-12) {if(x< -1e-6)return {};}
            else if(d>0)lo=std::max(lo,(-1e-6-x)/d);
            else hi=std::min(hi,(-1e-6-x)/d);
        }
        if(lo>hi)return {};
        return std::pair{lo,hi};
    }
    bool support_footprint_path(int u,int v,Point a,Point b) const {
        if(nodes[u].support<0 && nodes[v].support<0)return true;
        // step_clear already proved standing at both endpoints. Its centre to
        // endpoint legs often have exactly zero length; do not rebuild a union.
        if(a.x==b.x && a.y==b.y && a.z==b.z)return true;
        std::vector<assets::NavigationFace> ground;
        for(int endpoint:{u,v}) {
            const auto &n=nodes[endpoint];
            if(n.support>=0 && (endpoint==u || n.support!=nodes[u].support))
                support_footprints[n.support].append_corridor_faces(ground,a,b,movement.body_radius,n.support_offset);
        }
        const float low_x=std::min(a.x,b.x)-movement.body_radius-.001f;
        const float high_x=std::max(a.x,b.x)+movement.body_radius+.001f;
        const float low_z=std::min(a.z,b.z)-movement.body_radius-.001f;
        const float high_z=std::max(a.z,b.z)+movement.body_radius+.001f;
        for(int i:nearby(mix(a,b,.5f),horizontal(a,b)*.5f+movement.body_radius+.01f)) {
            const auto &n=nodes[i];
            if(n.face.area || n.bridge>=0 || n.auxiliary)continue;
            // Ordinary navigation is confirmed ground; dynamic pieces must
            // belong to the endpoint resources already carried by this edge.
            if(n.support>=0 && n.support!=nodes[u].support && n.support!=nodes[v].support)continue;
            float min_x=INFINITY,max_x=-INFINITY,min_z=INFINITY,max_z=-INFINITY;
            for(unsigned k=0;k<n.face.count;++k) {
                min_x=std::min(min_x,n.face.points[k].x);max_x=std::max(max_x,n.face.points[k].x);
                min_z=std::min(min_z,n.face.points[k].z);max_z=std::max(max_z,n.face.points[k].z);
            }
            if(max_x<low_x || min_x>high_x || max_z<low_z || min_z>high_z)continue;
            if(n.triangles.empty())ground.push_back(n.face);
            else for(auto index:n.triangles) {
                assets::NavigationFace face;face.count=3;
                for(unsigned k=0;k<3;++k)face.points[k]=scene.triangles[index*3+k];
                ground.push_back(face);
            }
        }
        return assets::support_corridor_contains(ground,a,b,movement.body_radius,walk_step_height);
    }
    bool step_clear(int u,int v,Point a,Point b) const {
        if(horizontal(a,b)>2.f || std::abs(a.y-b.y)>walk_step_height ||
           !support_clear(u,a) || !support_clear(v,b))return false;
        // Prove the complete swept footprint using physical endpoint patches,
        // including portions pruned from graph faces as duplicate NavMesh.
        // Checking only graph-face centreline intervals invents seams at that
        // pruning boundary. The stronger corridor proof still rejects holes.
        if(!support_footprint_path(u,v,a,b) ||
           !support_footprint_path(u,u,nodes[u].center,a) ||
           !support_footprint_path(v,v,b,nodes[v].center))return false;
        Point high_a=a,high_b=b;high_a.y=high_b.y=std::max(a.y,b.y);
        for(auto leg:{std::pair{a,high_a},std::pair{high_a,high_b},std::pair{high_b,b}})
            if(!body_clear(leg.first,leg.second) ||
               !conditional_body_clear(u,leg.first,leg.second) ||
               !conditional_body_clear(v,leg.first,leg.second))return false;
        return true;
    }
    void build_support_walk() {
        // Dense static rock/floor meshes already have validated reciprocal
        // portal walks. Do not re-prove every nearby pair inside the same
        // usable component. Static resources are all already active in this
        // graph; a change of the active set rebuilds it. Different static mesh
        // instance IDs therefore need not duplicate the same connectivity.
        // Only exact, unconditional, bidirectional walks with identical gate
        // dependencies can establish this equivalence. Dynamic resources stay
        // separate because their availability can have different conditions.
        std::vector<int> component(nodes.size());std::iota(component.begin(),component.end(),0);
        auto root=[&](int i) {while(component[i]!=i){component[i]=component[component[i]];i=component[i];}return i;};
        std::set<std::uint64_t> permanent;
        for(const auto &patch:source_scene.supports)
            if(patch.provenance.value("source","")=="authored-static-base-partition" &&
               std::binary_search(active_support_ids.begin(),active_support_ids.end(),patch.id))
                permanent.insert(patch.id);
        std::vector<std::vector<std::uint64_t>> conditions(nodes.size());
        for(size_t i=0;i<nodes.size();++i)
            for(auto id:nodes[i].gates)if(!permanent.contains(id))conditions[i].push_back(id);
        auto equivalent=[&](const Edge &e) {
            if(e.action!=Action::walk || e.check || e.device || e.validation ||
               !static_floor_supports.contains(nodes[e.from].support) ||
               !static_floor_supports.contains(nodes[e.to].support) ||
               conditions[e.from]!=conditions[e.to])return false;
            const auto &expected=conditions[e.from];size_t next=0;
            for(auto id:e.gates)if(!permanent.contains(id)) {
                if(next==expected.size() || expected[next++]!=id)return false;
            }
            return next==expected.size();
        };
        for(const auto &e:edges) {
            if(!equivalent(e))continue;
            if(!std::any_of(nodes[e.to].out.begin(),nodes[e.to].out.end(),[&](int id) {
                return edges[id].to==e.from && equivalent(edges[id]);
            }))continue;
            const auto a=root(e.from),b=root(e.to);if(a!=b)component[b]=a;
        }
        for(size_t i=0;i<component.size();++i)component[i]=root(int(i));
        std::vector<signed char> usable_centres(nodes.size(),-1);
        auto usable=[&](int i) {
            if(nodes[i].support<0)return true;
            if(usable_centres[i]<0)usable_centres[i]=
                support_clear(i,nodes[i].center) && body_clear(nodes[i].center,nodes[i].center) &&
                conditional_body_clear(i,nodes[i].center,nodes[i].center)?1:0;
            return usable_centres[i]!=0;
        };
        // Dynamic collision treads have no authored polygon neighbours across
        // risers. Join only actual overlapping/contacting floor projections;
        // the existing step height and complete body sweep remain mandatory.
        for(int i=0;i<int(nodes.size());++i) {
            if(nodes[i].support<0 || nodes[i].face.area || nodes[i].bridge>=0)continue;
            checkpoint();
            // Every emitted support edge traverses its refined node centre.
            // A centre with no body/headroom cannot contribute any such edge;
            // reject it once before scanning a dense neighbourhood.
            if(!usable(i))continue;
            float extent=0;
            for(unsigned k=0;k<nodes[i].face.count;++k)
                extent=std::max(extent,horizontal(nodes[i].center,nodes[i].face.points[k]));
            for(int j:nearby(nodes[i].center,extent+2.f)) {
                if(i==j || nodes[j].face.area || nodes[j].bridge>=0 ||
                   (nodes[j].support>=0 && j<i))continue;
                if(root(i)==root(j))continue;
                if(!usable(j))continue;
                const auto center=nodes[i].center;
                auto a=on_face(i,nodes[j].center);
                auto from_inward=sub(center,a);const auto from_distance=horizontal(center,a);
                if(from_distance>.01f)a=on_face(i,add(a,mul(from_inward,std::min((movement.body_radius+.05f)/from_distance,1.f))));
                auto b=on_face(j,a);
                const auto inward=sub(nodes[j].center,b);const auto d=horizontal(b,nodes[j].center);
                if(d>.01f)b=on_face(j,add(b,mul(inward,std::min(.4f/d,1.f))));
                for(auto pair:{std::pair{a,b},std::pair{center,nodes[j].center}}) {
                    if(!step_clear(i,j,pair.first,pair.second))continue;
                    const auto before=edges.size();
                    edge(i,j,pair.first,pair.second,Action::walk);
                    // This proof uses abs(step height), the same floor union,
                    // and the same raised capsule legs in either direction.
                    // Reversing a walk step does not need a second union sweep.
                    edge(j,i,pair.second,pair.first,Action::walk);
                    if(edges.size()==before+2 && equivalent(edges[before]) && equivalent(edges[before+1])) {
                        const auto u=root(i),v=root(j);if(u!=v)component[v]=u;
                        break;
                    }
                }
            }
        }
    }
    bool conditional_body_clear(int node,Point a,Point b) const {
        if(node<0 || nodes[node].conditional_solid<0)return true;
        const auto &n=nodes[node];const auto &mesh=conditional_solids[n.conditional_solid];
        a=sub(a,n.support_offset);b=sub(b,n.support_offset);
        const float radius=movement.body_radius,height=movement.body_height;
        if(!mesh.overlaps_bounds({std::min(a.x,b.x)-radius,std::min(a.y,b.y)+.08f,std::min(a.z,b.z)-radius},
                                 {std::max(a.x,b.x)+radius,std::max(a.y,b.y)+height,std::max(a.z,b.z)+radius}))return true;
        // The same sampled capsule envelope as static collision, in this
        // platform's reference pose. Other future poses are never obstacles.
        for(auto offset:{Point{},Point{radius,0,0},Point{-radius,0,0},Point{0,0,radius},Point{0,0,-radius}}) {
            const bool centre=offset.x==0 && offset.z==0;
            const float foot=centre?.08f:radius,head=centre?height:height-radius;
            for(float y:{foot,height*.5f,head}) {
                offset.y=y;if(mesh.intersects_segment(add(a,offset),add(b,offset)))return false;
            }
            offset.y=foot;const auto low=add(b,offset);offset.y=head;
            if(mesh.intersects_segment(low,add(b,offset)))return false;
        }
        return true;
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
              std::uint64_t device = 0, std::array<int, 2> stops = {-1, -1},
              std::uint64_t access = 0, std::uint64_t boarding = 0) {
        if (u == v || nodes[u].face.area || nodes[v].face.area)
            return;
        if(!boarding && nodes[v].bridge>=0) {
            const auto &to=bridges[nodes[v].bridge];
            const auto *from=nodes[u].bridge>=0?&bridges[nodes[u].bridge]:nullptr;
            if(to.platform_link>=0 && (!from || from->platform_link!=to.platform_link)) {
                const auto &link=scene.connections[to.platform_link];
                if(link.platform_motion=="callable_waypoints") {
                    for(const auto &operation:link.platform_access)
                        if(operation.from==to.platform_stop && operation.operation_id)
                            edge(u,v,a,b,action,check,sprint,device,stops,access,operation.operation_id);
                    return; // no source-side call means no hypothetical boarding surface
                }
            }
        }
        if(action!=Action::platform && nodes[u].bridge>=0 && nodes[v].bridge>=0) {
            const auto &a=bridges[nodes[u].bridge],&b=bridges[nodes[v].bridge];
            if(a.platform_link>=0 && a.platform_link==b.platform_link && a.platform_stop!=b.platform_stop)
                return; // two future poses of one platform do not coexist
        }
        if(!support_clear(u,a) || !support_clear(v,b)) return;
        if((nodes[u].support>=0 && (!support_clear(u,nodes[u].center) || !body_clear(nodes[u].center,a) ||
                                   !conditional_body_clear(u,nodes[u].center,a))) ||
           (nodes[v].support>=0 && (!support_clear(v,nodes[v].center) || !body_clear(b,nodes[v].center) ||
                                   !conditional_body_clear(v,b,nodes[v].center)))) return;
        const bool platform_ride=action==Action::platform && nodes[u].bridge>=0 && nodes[v].bridge>=0 &&
            bridges[nodes[u].bridge].platform_link>=0 &&
            bridges[nodes[u].bridge].platform_link==bridges[nodes[v].bridge].platform_link;
        if(action==Action::platform) {
            // Boarding and riding must clear static walls/headroom as well as
            // have a real standing surface. Riding keeps the body fixed in
            // local space; do not sweep it through a stationary copy of itself.
            if(!body_clear(a,b))return;
            if(!platform_ride && (!conditional_body_clear(u,a,b) || !conditional_body_clear(v,a,b)))return;
        }
        if(action==Action::bridge && (nodes[u].conditional_solid>=0 || nodes[v].conditional_solid>=0) &&
            (!body_clear(a,b) || !conditional_body_clear(u,a,b) || !conditional_body_clear(v,a,b)))return;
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
        float penalty = (action == Action::walk || action == Action::bridge || platform_ride) ? 0
                        : action == Action::jump                             ? 9
                        : action == Action::drop                             ? 25
                                                                             : 20;
        float cost = distance(nodes[u].center, a) + distance(a, b) + distance(b, nodes[v].center) + penalty;
        const bool pending =
            defer_validation && options.lazy_validation && (action == Action::jump || action == Action::drop);
        auto dependencies = path_gates(a, b, action, sprint);
        if (access) dependencies.push_back(access);
        if (boarding) dependencies.push_back(boarding);
        for (int endpoint : {u,v})
            dependencies.insert(dependencies.end(),nodes[endpoint].gates.begin(),nodes[endpoint].gates.end());
        for (auto pair : {std::pair{nodes[u].center, a}, std::pair{b, nodes[v].center}}) {
            auto ids = gate_dependencies(pair.first, pair.second);
            dependencies.insert(dependencies.end(), ids.begin(), ids.end());
        }
        std::sort(dependencies.begin(), dependencies.end());
        dependencies.erase(std::unique(dependencies.begin(), dependencies.end()), dependencies.end());
        for (int id : nodes[u].out) {
            auto &e = edges[id];
            if (e.to != v || e.action != action || e.device != device || e.stops != stops ||
                e.gates != dependencies)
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
                         sprint, device, std::max(cost, .001f), pending ? 1u : 0u, stops,
                         std::move(dependencies)});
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
                    if (split_nodes.contains(k))
                        continue;
                    int limit = nodes[i].bridge >= 0 ? int(nodes.size()) : int(scene.faces.size());
                    assets::require(k < limit && nodes[k].bridge == nodes[i].bridge,
                                    "Invalid navigation adjacency");
                    auto &g = nodes[k].face;
                    if (std::find(g.neighbours.begin(), g.neighbours.begin() + g.count, i) ==
                        g.neighbours.begin() + g.count)
                        continue;
                    auto m = mix(a, b, .5f);
                    bool bridge = nodes[i].bridge >= 0;
                    const auto action=bridge && bridges[nodes[i].bridge].platform_link<0?Action::bridge:Action::walk;
                    edge(i, k, on_face(i, m), on_face(k, m), action, bridge,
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
                        if(nodes[i].support>=0) {
                            const auto inward=sub(nodes[i].center,p);const float d=horizontal(nodes[i].center,p);
                            if(d>.01f)p=on_face(i,add(p,mul(inward,std::min((movement.body_radius+.05f)/d,.9f))));
                        }
                        for (int shore : nearby(p, radius)) {
                            // Use the installation's ordinary navigation shore,
                            // never a different conditional bridge or a guessed prop top.
                            if (shore >= int(scene.faces.size()) && nodes[shore].split_parent < 0)
                                continue;
                            auto q = on_face(shore, p);
                            if (std::abs(p.x - q.x) > extent.x ||
                                std::abs(p.y - q.y) > std::min(extent.y, .39f) ||
                                std::abs(p.z - q.z) > extent.z || wall(p, q) == 2)
                                continue;
                            const auto action=bridge.platform_link>=0?Action::platform:Action::bridge;
                            edge(i, shore, p, q, action, true, false, bridge.device);
                            edge(shore, i, q, p, action, true, false, bridge.device);
                        }
                    }
                }
            }
        }
    }
    void build_devices() {
        for (const auto &link : scene.connections) {
            checkpoint();
            if(link.kind=="platform" && !link.platform_decks.empty()) {
                const int index=int(&link-scene.connections.data());
                std::vector<const Bridge *> stops(link.points.size());
                for(const auto &deck:bridges) if(deck.platform_link==index)
                    stops.at(deck.platform_stop)=&deck;
                for(auto leg:link.platform_legs) {
                    assets::require(leg[0]>=0 && leg[1]>=0 && leg[0]<int(stops.size()) &&
                        leg[1]<int(stops.size()) && leg[0]!=leg[1],"Invalid platform leg");
                    const auto a=stops[leg[0]],b=stops[leg[1]];
                    if(!a || !b)continue;
                    assets::require(a->end-a->begin==b->end-b->begin,"Platform rigid deck correspondence mismatch");
                    for(int k=0;k<a->end-a->begin;++k) {
                        const int from=a->begin+k,to=b->begin+k;
                        // Corresponding positions on the real deck stay with
                        // the moving object; no root-origin snap/height guess.
                        if(link.platform_motion=="callable_waypoints") {
                            for(const auto &operation:link.platform_access)
                                if(operation.from==leg[0] && operation.to==leg[1] && operation.operation_id)
                                    edge(from,to,nodes[from].center,nodes[to].center,Action::platform,true,false,
                                         link.source,{leg[0],leg[1]},operation.operation_id);
                        } else edge(from,to,nodes[from].center,nodes[to].center,Action::platform,true,false,
                                    link.source,{leg[0],leg[1]});
                    }
                }
                continue;
            }
            if ((link.kind != "jump" && link.kind != "lift" && link.kind != "rope" &&
                 link.kind != "platform") ||
                link.points.size() < 2)
                continue;
            Action action = link.kind == "lift"       ? Action::lift
                            : link.kind == "rope"     ? Action::rope
                            : link.kind == "platform" ? Action::platform
                                                      : Action::assisted;
            if (action == Action::lift) {
                // A call button's own lock is independent of the elevator's
                // unlocked-floor mask. Keep every explicit boarding option;
                // the button at the destination is only an exit location.
                for (const auto &from : link.buttons) {
                    if (!from.id || from.id == link.source || from.inferred || from.stop >= link.points.size()) continue;
                    for (const auto &to : link.buttons) {
                        if (!to.id || to.inferred || to.stop >= link.points.size() || from.stop == to.stop) continue;
                        auto u = snap(from.position, 1.5f, 1.25f, 2);
                        auto v = snap(to.position, 1.5f, 1.25f, 2);
                        if (u.face < 0 || v.face < 0) continue;
                        edge(u.face, v.face, u.point, v.point, action, true, false, link.source,
                             {int(from.stop), int(to.stop)}, from.id);
                    }
                }
                continue;
            }
            for (size_t i = 0; i < link.points.size(); ++i)
                for (size_t j = 0; j < link.points.size(); ++j) {
                    if (i == j || (link.kind == "jump" && i != 0))
                        continue;
                    Point a = link.points[i], b = link.points[j];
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
                    edge(u.face, v.face, u.point, v.point, action, true, false, link.source);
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
            // Cooked collider tops are finely triangulated. Their outer
            // boundary can lie on steep/narrow rim triangles while perfectly
            // usable take-off points are in interior triangles. Seed verified
            // centres as well; run-up still has to stay on the same real pose.
            if(n.conditional_solid>=0 && support_clear(i,n.center)) {
                const Launch l{i,n.center};launches[cell(n.center,8)].push_back(l);
                air_launches.push_back(l);boundary_points[i].push_back(n.center);
            }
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
                        if(!support_clear(i,p)) continue;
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
                        if (edges[id].action == Action::walk &&
                            std::all_of(edges[id].gates.begin(),edges[id].gates.end(),[&](auto dependency) {
                                return std::binary_search(active_support_ids.begin(),active_support_ids.end(),dependency);
                            }) &&
                            component[edges[id].to] < 0) {
                            component[edges[id].to] = component[i];
                            todo.push_back(edges[id].to);
                        }
            }
        static_walk_component = std::move(component);
        air_prepared = true;
    }
    bool build_air(bool bridges_only = false, int start = -1, int goal = -1, bool exhaustive = false,
                   size_t launch_budget = std::numeric_limits<size_t>::max()) {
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
        size_t batch_edges = edges.size(), batch_launches = 0, processed_launches = 0;
        while (air_cursor < air_order.size()) {
            if ((batch_launches & 63) == 0)
                checkpoint();
            visit(air_order[air_cursor]);
            // Advance only after every destination for this launch was checked.
            // Early completion keeps the entire unvisited suffix for later goals.
            ++air_cursor;
            if (++processed_launches >= launch_budget)
                return air_cursor == air_order.size();
            if (++batch_launches == 64) {
                if (!exhaustive && edges.size() != batch_edges) {
                    cached_goal = -1;
                    reverse(goal);
                    if (std::isfinite(distances[start]))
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
            return horizontal(p, q) <= .002f && std::abs(q.y - a.y) <= .4f && support_clear(face,q);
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
                if (mechanism_snapshot && nodes[i].bridge >= 0 && nodes[i].bridge != nodes[source].bridge)
                    continue;
                // Door-separated fragments still provide continuous ground.
                // path_gates records the run-up's door dependencies separately.
                if (walk_group(i) != walk_group(source) &&
                    !(mechanism_snapshot && nodes[i].bridge < 0 && nodes[source].bridge < 0 &&
                      walk_component[i] == walk_component[source]))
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
                if (horizontal(q, p) <= .002f && dy <= .4f && dy < best && support_clear(c.face,q)) {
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
                !body_clear(first ? *support : previous, *support) ||
                !conditional_body_clear(source,first ? *support : previous,*support))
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
                      std::vector<CollisionRay> *batch = nullptr, int destination = -1) const {
        if (defer_validation && options.lazy_validation)
            return true;
        ++stats.flight_calls;
        if(destination<0)destination=snap(b,.015f,.08f,.08f).face;
        if(!support_clear(source,a) || destination<0) return false;
        if(nodes[source].bridge>=0 && nodes[destination].bridge>=0) {
            const auto &from=bridges[nodes[source].bridge],&to=bridges[nodes[destination].bridge];
            if(from.platform_link>=0 && from.platform_link==to.platform_link && from.platform_stop!=to.platform_stop)
                return false;
        }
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
            if (!clear || !conditional_body_clear(source,previous,p) || !conditional_body_clear(destination,previous,p))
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
                struct Pair { Point a,b; size_t ordinal; };
                struct FilteredSource { size_t examined=0; std::vector<Pair> pairs; };
                // Bound temporary memory by source batches. No worker mutates
                // the graph, state labels, statistics, or collision caches.
                for(size_t begin=0;begin<sources.size();) {
                    size_t end=begin,work=0;
                    do {
                        work+=boundary_points[sources[end]].size()*(points.size()+1);
                        ++end;
                    } while(end<sources.size() && end-begin<256 && work<250000);
                    auto filtered=candidate_filter.transform(end-begin,[&](size_t index,CandidateFilter::StopToken stop) {
                        FilteredSource result;
                        const int source=sources[begin+index];
                        if(!exhaustive && std::isfinite(distances[source]) && !options.lazy_validation) return result;
                        for(auto a:boundary_points[source]) {
                            if(stop.stop_requested()) return result;
                            const auto projected=on_face(landing,a);
                            for(size_t j=0;j<=points.size();++j) {
                                const auto b=j<points.size()?points[j]:projected;
                                ++result.examined;
                                if(descending_candidate(movement,a,b)) result.pairs.push_back({a,b,result.examined});
                            }
                        }
                        return result;
                    },[&]{checkpoint();},work);
                    stats.candidate_workers=std::max(stats.candidate_workers,candidate_filter.workers_used());
                    auto charge=[&](size_t count) {
                        const auto used=std::min(count,pair_budget-processed_pairs);
                        processed_pairs+=used;stats.upper_pairs+=used;
                        if(used==count)return true;
                        if(edges.size()!=batch_edges){cached_goal=-1;reverse(goal);}
                        return false;
                    };
                    for(size_t index=0;index<filtered.size();++index) {
                        checkpoint();
                        const int source=sources[begin+index];
                        const auto &result=filtered[index];
                        size_t previous=0;
                        for(const auto &pair:result.pairs) {
                            if(!charge(pair.ordinal-previous))return;
                            previous=pair.ordinal;
                            ++stats.broadphase_passed;
                            const auto a=pair.a,b=pair.b;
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
                            if (dominated) continue;
                            auto sprint = descending_jump(source, a, b);
                            if (!sprint) continue;
                            size_t old_edges = edges.size();
                            edge(source, landing, a, b, Action::drop, true, *sprint);
                            if (!exhaustive && edges.size() != old_edges && walk_group(source) == walk_group(start)) {
                                cached_goal = -1;
                                reverse(goal);
                                if (std::isfinite(distances[start])) return;
                            }
                        }
                        if(!charge(result.examined-previous))return;
                    }
                    begin=end;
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
                const size_t refresh_interval = exhaustive ? std::min(size_t{1024}, landing_budget) : 64;
                if (++batch_landings % refresh_interval == 0 && edges.size() != batch_edges) {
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
        ++stats.reverse_searches;
        stats.phase = "reverse";
        distances.assign(nodes.size(), INFINITY);
        next.assign(nodes.size(), -1);
        using Q = std::pair<float, int>;
        std::priority_queue<Q, std::vector<Q>, std::greater<Q>> q;
        auto seed=[&](int face,float cost) {
            if(cost<distances[face]){distances[face]=cost;q.emplace(cost,face);}
        };
        if (goal == target_set) {
            for (const auto &t : terminals)
                if (!t.disabled && t.cost < distances[t.support.face]) {
                    distances[t.support.face] = t.cost;
                    q.emplace(t.cost, t.support.face);
                }
        } else if(goal==approach_set) {
            for(int destination:approach_goals) {
                if(destination==target_set) {
                    for(const auto &t:terminals) if(!t.disabled) seed(t.support.face,t.cost);
                } else seed(destination,0);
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
                if (pending.size() >= 512)
                    break;
            }
            if (pending.size() >= 512)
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
        for (int id : pending) {
            checkpoint();
            auto &e = edges[id];
            float seconds = flight_seconds(e);
            size_t first = rays.size();
            bool clear =
                seconds > 0 &&
                flight_clear(e.from, e.a, e.b, e.sprint ? traversal::Gait::sprint : traversal::Gait::run,
                             seconds, options.gpu ? &rays : nullptr,e.to);
            if (!clear) {
                e.validation = 2;
                ++progress.rejected;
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
                                        e.sprint ? traversal::Gait::sprint : traversal::Gait::run, w.seconds,nullptr,e.to);
            e.validation = blocked ? 2 : 0;
            if (blocked) {
                ++progress.rejected;
            } else
                ++progress.validated;
        }
        progress.collision_ms += std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
        publish();
        // Speculative neighbours are useful batch work, but a rejected neighbour
        // is not a reason to reject the actual route that requested validation.
        const bool valid=std::all_of(path_pending.begin(),path_pending.end(),
            [&](int id){return edges[id].validation==0;});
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
        bool reference_only = false;
    };
    struct MechanismStep {
        int edge = -1, activation = -1;
    };
    std::vector<Activation> activations(bool &unknown) const {
        std::vector<Activation> out;
        if (!mechanism_context || !options.allow_activation)
            return out;
        std::map<std::uint64_t, std::string> kinds;
        for (const auto &link : scene.connections) {
            if (link.kind != "control")
                kinds.emplace(link.source, link.kind);
            if(link.platform_motion=="callable_waypoints")
                for(const auto &operation:link.platform_access)
                    kinds.emplace(operation.operation_id,"platform-operation");
        }
        for (const auto &control : mechanism_snapshot->controls) {
            auto target = mechanism_states.find(control.target);
            auto kind = kinds.find(control.target);
            if (!control.id || target == mechanism_states.end() || kind == kinds.end() ||
                (target->second.availability != mechanisms::Availability::closed &&
                 !(target->second.manual_puzzle && target->second.availability == mechanisms::Availability::unknown)))
                continue;
            if (kind->second != "bridge" && kind->second != "rope" && kind->second != "door" &&
                kind->second != "platform-operation") {
                unknown |= control.can_activate != mechanisms::TriState::no;
                continue;
            }
            if (control.can_activate == mechanisms::TriState::unknown)
                unknown = true;
            const bool reference_only=options.allow_unconfirmed && kind->second=="platform-operation" &&
                control.manual_puzzle && control.can_activate==mechanisms::TriState::unknown;
            if ((control.can_activate != mechanisms::TriState::yes && !reference_only) ||
                (!control.permanent_unlock && !control.manual_puzzle) ||
                (!target->second.permanent_unlock && !target->second.manual_puzzle)) {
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
            std::vector<Candidate> surfaces;
            if (control.manual_puzzle) {
                for (const auto &region:control.regions) {
                    const auto &c=region.center;
                    Point anchor{c[0],c[1]-region.body_offset,c[2]};
                    const auto &h=region.half_size;
                    float radius=region.sphere?region.radius:std::hypot(h[0],h[1],h[2]);
                    for(int face:nearby(anchor,radius)) {
                        std::vector<Point> samples{on_face(face,anchor),nodes[face].center};
                        for(unsigned k=0;k<nodes[face].face.count;++k) samples.push_back(nodes[face].face.points[k]);
                        for(const auto &polygon:region.polygons) {
                            std::vector<Point> overlap;
                            for(const auto &p:polygon) overlap.push_back({p[0],p[1],p[2]});
                            const auto &floor=nodes[face].face;
                            float area=0;
                            for(unsigned k=0;k<floor.count;++k) {
                                const auto a=floor.points[k],b=floor.points[(k+1)%floor.count];
                                area+=a.x*b.z-b.x*a.z;
                            }
                            const float sign=area>=0?1.f:-1.f;
                            for(unsigned k=0;k<floor.count && !overlap.empty();++k) {
                                const auto a=floor.points[k],b=floor.points[(k+1)%floor.count];
                                auto side=[&](Point p){return sign*((b.x-a.x)*(p.z-a.z)-(b.z-a.z)*(p.x-a.x));};
                                std::vector<Point> clipped;
                                auto previous=overlap.back();float before=side(previous);
                                for(auto current:overlap) {
                                    float after=side(current);
                                    if((before>=0)!=(after>=0))
                                        clipped.push_back(mix(previous,current,before/(before-after)));
                                    if(after>=0)clipped.push_back(current);
                                    previous=current;before=after;
                                }
                                overlap=std::move(clipped);
                            }
                            if(overlap.size()>=3) {
                                Point center{};
                                for(auto p:overlap) {center=add(center,p);samples.push_back(on_face(face,p));}
                                samples.push_back(on_face(face,mul(center,1.f/overlap.size())));
                            }
                        }
                        for(auto p:samples) {
                            if (!mechanisms::contains(region,{p.x,p.y,p.z}) || !support_clear(face,p)) continue;
                            Candidate candidate;candidate.face=face;candidate.point=p;
                            surfaces.push_back(candidate);break;
                        }
                    }
                }
            } else surfaces.push_back(snap(position, 1.5f, 1.25f, 2.f));
            if(surfaces.empty()) unknown=true;
            for(const auto &surface:surfaces) {
            if(surface.face<0){unknown=true;continue;}
            if (wall(nodes[surface.face].center, surface.point) == 2) continue;
            auto existing = std::find_if(out.begin(), out.end(), [&](const auto &a) {
                return a.control == control.id && a.face == surface.face &&
                       distance(a.point, surface.point) < .01f && a.reference_only==reference_only;
            });
            if (existing == out.end()) {
                out.push_back({control.id, surface.face, surface.point, {control.target},reference_only});
            } else {
                existing->targets.push_back(control.target);
            }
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
        ++progress.mechanism_searches;
        progress.mechanism_labels = progress.mechanism_transitions = 0;
        progress.mechanism_state_limit = options.mechanism_state_limit;
        progress.mechanism_transition_limit = options.mechanism_transition_limit;
        progress.mechanism_limit.clear();
        progress.reference_search = permit_unknown;
        struct SearchTime {
            Progress &progress;
            Clock::time_point begin = Clock::now();
            ~SearchTime() {
                progress.search_ms += std::chrono::duration<double, std::milli>(Clock::now()-begin).count();
            }
        } search_time{progress};
        publish(true);
        auto edge_unknown = [&](const Edge &edge,const Unlocks &unlocked) {
            auto pending=[&](std::uint64_t id) { return unknown_device(id) &&
                !std::binary_search(unlocked.begin(),unlocked.end(),id); };
            bool result=pending(edge.device);
            for(auto id:edge.gates) result|=pending(id);
            for(int node:{edge.from,edge.to}) {
                if(nodes[node].bridge>=0) result|=pending(bridges[nodes[node].bridge].device);
                for(auto id:nodes[node].gates) result|=pending(id);
            }
            return result;
        };
        std::vector<float> relaxed;
        if (options.mechanism_state_heuristic) {
            // Grant every available control for free ONLY in this lower bound.
            // Thus every real label remains a subset, but permanently blocked
            // gates cannot keep attracting A* into impossible switch detours.
            // The forward search still has to physically visit each control.
            Unlocks possible;
            for(const auto &control:controls)
                if(!control.reference_only || permit_unknown)
                    possible.insert(possible.end(),control.targets.begin(),control.targets.end());
            std::sort(possible.begin(),possible.end());
            possible.erase(std::unique(possible.begin(),possible.end()),possible.end());
            relaxed.assign(nodes.size(),INFINITY);
            using ReverseEntry=std::pair<float,int>;
            std::priority_queue<ReverseEntry,std::vector<ReverseEntry>,std::greater<ReverseEntry>> reverse_queue;
            auto seed=[&](int node,float cost) {
                if(cost<relaxed[node]) { relaxed[node]=cost;reverse_queue.emplace(cost,node); }
            };
            if(goal==target_set) {
                for(const auto &t:terminals) if(!t.disabled) seed(t.support.face,t.cost);
            } else seed(goal,0);
            while(!reverse_queue.empty()) {
                const auto [cost,node]=reverse_queue.top();reverse_queue.pop();
                if(cost!=relaxed[node]) continue;
                for(int id:nodes[node].in) {
                    if((++progress.mechanism_reverse_checks & 1023)==0) checkpoint();
                    const auto &edge=edges[id];
                    if(!edge_open(edge,possible)) {
                        if(edge.validation!=2) unknown|=edge_unknown(edge,possible);
                        continue;
                    }
                    const float extra=permit_unknown && edge_unknown(edge,possible)?10000.f:0.f;
                    seed(edge.from,cost+edge.cost+extra);
                }
            }
        }
        const auto &remaining=options.mechanism_state_heuristic?relaxed:distances;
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
            return std::isfinite(remaining[n]) ? remaining[n] : 0.f;
        };
        auto offer = [&](int node, const Unlocks &unlocked, float cost, int parent, MechanismStep via) {
            // Even granting every device cannot connect this branch. Expanding
            // switch combinations here only multiplies a proven dead end.
            if (!std::isfinite(remaining[node])) return;
            auto key = Key{node, unlocked};
            auto found = index.find(key);
            if (found == index.end()) {
                if (labels.size() >= options.mechanism_state_limit) {
                    limit = true;
                    progress.mechanism_limit = "states";
                    return;
                }
                size_t id = labels.size();
                index.emplace(std::move(key), id);
                labels.push_back({node, parent, unlocked, cost, via});
                progress.mechanism_labels = labels.size();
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
                    auto terminal_dependencies =
                        gate_dependencies(nodes[current.node].center, t.support.point);
                    if (t.kind == Endpoint::flight) {
                        auto ids =
                            path_gates(t.support.point, t.touchdown, Action::jump, t.sprint, t.seconds);
                        terminal_dependencies.insert(terminal_dependencies.end(), ids.begin(), ids.end());
                    }
                    if (!gates_open(terminal_dependencies, current.unlocked)) {
                        for (auto id : terminal_dependencies)
                            unknown |= unknown_device(id);
                        continue;
                    }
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
                    progress.mechanism_limit = "transitions";
                    break;
                }
                progress.mechanism_transitions = transitions;
                if ((transitions & 1023) == 0)
                    checkpoint();
                const auto &edge = edges[edge_id];
                if (!edge_open(edge, current.unlocked)) {
                    if (edge.validation != 2) {
                        unknown |= unknown_device(edge.device);
                        for (auto id : edge.gates)
                            unknown |= unknown_device(id);
                        for (int node : {edge.from, edge.to})
                            if (nodes[node].bridge >= 0)
                                unknown |= unknown_device(bridges[nodes[node].bridge].device);
                    }
                    continue;
                }
                // An unknown edge can generate a reference route only. Prefer
                // confirmed detours, while never overriding a known closure.
                const float uncertainty_cost=permit_unknown && edge_unknown(edge,current.unlocked) ? 10000.f : 0.f;
                offer(edge.to, current.unlocked, cost + edge.cost + uncertainty_cost, int(id), {edge_id, -1});
                if (limit)
                    break;
            }
            for (int control_id : at[current.node]) {
                const auto &control = controls[control_id];
                if(control.reference_only && !permit_unknown)continue;
                if (!node_open(current.node, current.unlocked) ||
                    !gates_open(gate_dependencies(nodes[current.node].center, control.point),
                                current.unlocked))
                    continue;
                Unlocks unlocked;
                std::set_union(current.unlocked.begin(), current.unlocked.end(),
                               control.targets.begin(), control.targets.end(), std::back_inserter(unlocked));
                if (unlocked == current.unlocked)
                    continue;
                // Account for physically visiting the switch; the predecessor
                // chain preserves it even when this requires an out-and-back.
                float extra = 2 * distance(nodes[current.node].center, control.point) + 3.f +
                    (control.reference_only?10000.f:0.f);
                offer(current.node, unlocked, cost + extra, int(id), {-1, control_id});
            }
        }
        return limit ? std::nullopt : finish();
    }
    Route mechanism_route(Candidate start, Candidate goal, Route out) {
        permit_unknown=false;
        out.mechanism_revision = mechanism_snapshot ? mechanism_snapshot->revision : 0;
        const int search_goal = goal.face;
        bool unknown = mechanism_snapshot && !mechanism_context, limit = false;
        std::vector<Activation> controls;
        bool activation_phase = false;
        std::optional<std::vector<MechanismStep>> path;
        bool upper_complete = false;
        bool upper_preview = false;
        bool local_air = air_built;
        bool reference_tried = false;
        bool confirmed_limit = false;
        std::optional<Progress> limited_confirmed_search;
        for (;;) {
            checkpoint();
            defer_validation = options.lazy_validation;
            reverse(goal.face);
            // Device states can only remove edges from this optimistic graph.
            // Until geometry connects the endpoints, a state-aware reverse
            // search cannot help; continue generating jump/drop connections.
            const bool geometrically_connected = std::isfinite(distances[start.face]);
            path = geometrically_connected
                ? search_mechanisms(start.face, goal.face, controls, unknown, limit)
                : std::nullopt;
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
            if (geometrically_connected && options.staged_mechanism_search && !permit_unknown &&
                options.allow_unconfirmed && mechanism_context && !reference_tried && (local_air || limit)) {
                // A confirmed search gets first refusal on every geometry batch.
                // Missing device observations must not force all world-scale
                // drops and switch combinations to be generated before a clearly
                // labelled reference can be tried. Known closures stay closed.
                confirmed_limit = limit;
                if (limit) limited_confirmed_search=progress;
                limit = false;
                permit_unknown = true;
                reference_tried = true;
                continue;
            }
            if (confirmed_limit && !limit && limited_confirmed_search) {
                progress.mechanism_limit=limited_confirmed_search->mechanism_limit;
                progress.mechanism_labels=limited_confirmed_search->mechanism_labels;
                progress.mechanism_transitions=limited_confirmed_search->mechanism_transitions;
                progress.reference_search=false;
            }
            limit |= confirmed_limit;
            if (limit) break;
            if (options.staged_mechanism_search) {
                permit_unknown = false;
                reference_tried = false;
            }
            if (!bridge_air_built) {
                if (!bridges.empty())
                    build_air(true);
                bridge_air_built = true;
                cached_goal = -1;
                continue;
            }
            if (!activation_phase && options.allow_activation && mechanism_snapshot) {
                // Try reachable controls on the current graph before expanding
                // every possible world-scale detour. The state search still
                // requires reaching the control without using its future deck.
                // Prefer a currently usable path on this graph, not an
                // exhaustive proof that none exists anywhere in the map.
                activation_phase = true;
                controls = activations(unknown);
                if (!controls.empty())
                    continue;
            }
            if (!air_built) {
                // An optimistic bridge may already reach the goal, so the old
                // early exit would never expand a genuine detour to its switch.
                // Resume a retained suffix, then test the stateful route.
                // Optimistic connectivity alone cannot decide whether the
                // player can reach a closed bridge's control.
                air_built = build_air(false, start.face, goal.face, true, 2048);
                local_air = true;
                cached_goal = -1;
                continue;
            }
            if(!upper_preview) {
                // Give nearby cross-layer approaches one bounded turn before
                // materializing the full downward frontier across the map.
                prepare_air();
                build_upper_approaches(start.face,goal.face,64,250000,true);
                upper_preview=true;cached_goal=-1;
                continue;
            }
            if (!upper_complete) {
                prepare_air();
                // Controls are also landing-frontier goals. A long one-way drop
                // to a switch must be represented, without claiming a way back.
                std::set<int> destinations{goal.face};
                for (const auto &control : controls)
                    destinations.insert(control.face);
                // One multi-source reverse frontier is the union of all
                // destination/control frontiers. Do not rebuild the same
                // geometry once per overlapping operation-region polygon.
                approach_goals.assign(destinations.begin(),destinations.end());
                cached_goal = -1;
                reverse(approach_set);
                build_upper_approaches(start.face, approach_set,
                    options.staged_mechanism_search ? (geometrically_connected ? 64 : 1024)
                                                    : std::numeric_limits<size_t>::max(),
                    std::numeric_limits<size_t>::max(), true);
                upper_complete = true;
                for (size_t i=0; i<upper_checked.size(); ++i)
                    if (std::isfinite(distances[i]) && !upper_checked[i]) { upper_complete=false; break; }
                cached_goal = -1;
                continue;
            }
            if(!options.staged_mechanism_search && !permit_unknown && options.allow_unconfirmed && mechanism_context) {
                permit_unknown=true;
                cached_goal=-1;
                continue;
            }
            break;
        }
        defer_validation = false;
        if (!path || limit) {
            // Unknown devices encountered in dead-end branches do not explain
            // an absent geometric connection to the destination. reverse()
            // already ignores device states, gates and activation conditions;
            // an infinite distance therefore cannot be fixed by confirming a
            // switch. Only use this proof after a complete, current-context
            // search, never after cancellation or a state-space budget limit.
            bool disconnected = false;
            if (!limit && mechanism_context) {
                reverse(goal.face);
                disconnected = !std::isfinite(distances[start.face]);
            }
            out.status = !disconnected && (limit || unknown) ? Status::conditions_unconfirmed : Status::no_route;
            out.error = disconnected ? "navigation-graph-disconnected" : limit ? "mechanism-search-limit"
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
        auto append = [&](Point a, Point b, Action action, bool check, bool sprint, std::uint64_t device,
                          std::uint64_t control = 0, std::array<std::uint64_t, 2> supports = {},
                          std::array<int, 2> stops = {-1, -1}, float seconds = -1) {
            if (distance(a, b) < .01f && action != Action::activate && action != Action::jump && action != Action::drop)
                return;
            out.distance += distance(a, b);
            out.needs_check |= check;
            auto ids = path_gates(a, b, action, sprint, seconds);
            ids.insert(ids.end(),nodes[node].gates.begin(),nodes[node].gates.end());
            blocked |= !gates_open(ids, unlocked);
            out.segments.push_back(
                {a, b, action, check, sprint, device, control, supports, stops, std::move(ids)});
            if(action==Action::activate)
                for(const auto &link:scene.connections)
                    for(const auto &operation:link.platform_access)
                        if(operation.operation_id==device) out.segments.back().manual_transport=true;
        };
        auto walk_line = [&](Point a, Point b, bool check) {
            int bridge = nodes[node].bridge;
            int count = std::max(1, int(distance(a, b) / (nodes[node].support>=0?.15f:.8f)));
            Point previous = a;
            for (int i = 1; i <= count; ++i) {
                auto next_point = on_face(node, mix(a, b, i / float(count)));
                int w = wall(previous, next_point);
                blocked |= w == 2 || !support_clear(node,next_point);
                if(nodes[node].conditional_solid>=0)
                    blocked |= !body_clear(previous,next_point) || !conditional_body_clear(node,previous,next_point);
                const bool ordinary_bridge=bridge>=0 && bridges[bridge].platform_link<0;
                append(previous, next_point, ordinary_bridge ? Action::bridge : Action::walk,
                       check || w == 1 || nodes[node].auxiliary, false,
                       bridge >= 0 ? bridges[bridge].device : 0);
                previous = next_point;
            }
        };
        auto walk_to = [&](Point destination, bool check) {
            if (wall(point, destination) == 2 || (nodes[node].conditional_solid>=0 &&
                (!body_clear(point,destination) || !conditional_body_clear(node,point,destination)))) {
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
            const auto before=out.segments.size();
            append(edge.a, edge.b, edge.action, edge.check, edge.sprint, edge.device, 0,
                   {deck_device(edge.from), deck_device(edge.to)}, edge.stops);
            if(out.segments.size()>before) {
                auto &ids=out.segments.back().gates;
                ids.insert(ids.end(),edge.gates.begin(),edge.gates.end());
                std::sort(ids.begin(),ids.end()); ids.erase(std::unique(ids.begin(),ids.end()),ids.end());
            }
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
                   {device(goal.face), device(t.landing)}, {-1, -1}, t.seconds);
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
            refresh_route_state(out,mechanism_snapshot.get(),scene.id,scene.generation);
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
        if (!support_clear(t.support.face,t.support.point) || !body_clear(t.support.point, t.support.point) ||
            !body_clear(nodes[t.support.face].center, t.support.point)) return false;
        if (t.kind == Endpoint::flight)
            return flight_clear(t.support.face, t.support.point, t.touchdown,
                t.sprint ? traversal::Gait::sprint : traversal::Gait::run, t.seconds,nullptr,t.landing);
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
        permit_unknown=false;
        out.active_supports=active_support_ids;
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
    if (Impl::active_supports(impl->source_scene,snapshot.get())!=impl->active_support_ids) {
        auto next=std::make_unique<Impl>(impl->source_scene,impl->cancel,impl->options,impl->sink,snapshot);
        impl=std::move(next);
    } else impl->set_mechanisms(std::move(snapshot));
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
assets::Json Planner::debug_connectivity(int start, int goal) const {
    // Compact diagnostic for world-scale failures; exporting every candidate
    // edge can otherwise require gigabytes. Ignore device gates deliberately.
    auto reachable = [&](int seed, bool backwards) {
        std::vector<bool> seen(impl->nodes.size(), false);
        std::vector<int> queue;
        if (seed >= 0 && size_t(seed) < seen.size()) {
            seen[seed] = true;
            queue.push_back(seed);
        }
        for (size_t i = 0; i < queue.size(); ++i) {
            const auto &node = impl->nodes[queue[i]];
            for (int id : backwards ? node.in : node.out) {
                const auto &edge = impl->edges[id];
                const int next = backwards ? edge.from : edge.to;
                if (edge.validation == 2 || seen[next]) continue;
                seen[next] = true;
                queue.push_back(next);
            }
        }
        return seen;
    };
    const auto from_start = reachable(start, false), to_goal = reachable(goal, true);
    auto out = assets::Json{{"start", start}, {"goal", goal}, {"nodes", assets::Json::array()}};
    for (size_t i = 0; i < impl->nodes.size(); ++i) {
        const auto &node = impl->nodes[i];
        out["nodes"].push_back({node.center.x, node.center.y, node.center.z,
                                node.face.area, bool(from_start[i]), bool(to_goal[i])});
    }
    return out;
}
assets::Json Planner::debug_graph() const {
    auto out = assets::Json{{"nodes", assets::Json::array()}, {"edges", assets::Json::array()}};
    out["polygons"] = assets::Json::array();
    for (const auto &n : impl->nodes) {
        out["nodes"].push_back({n.center.x, n.center.y, n.center.z, n.face.area});
        auto polygon = assets::Json::array();
        for (unsigned k = 0; k < n.face.count; ++k) {
            const auto p = n.face.points[k];
            polygon.push_back({p.x, p.y, p.z});
        }
        out["polygons"].push_back(std::move(polygon));
    }
    for (const auto &e : impl->edges)
        out["edges"].push_back({e.from, e.to, int(e.action), e.device});
    out["door_edges"] = assets::Json::array();
    for (const auto &e : impl->edges)
        if (!e.gates.empty())
            out["door_edges"].push_back({{"from", e.from}, {"to", e.to}, {"gates", e.gates}});
    out["split_door_faces"] = impl->split_nodes.size();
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
                            {"reverse_searches", s.reverse_searches},
                            {"broadphase_passed", s.broadphase_passed},
                            {"candidate_workers", s.candidate_workers},
                            {"pose_cache_size", impl->launch_clear_cache.size()}};
    out["progress"] = progress_json(impl->progress);
    out["active_support_ids"]=impl->active_support_ids;
    out["active_support_faces"]=impl->scene.faces.size()-impl->source_scene.faces.size();
    out["moving_platforms"]=assets::Json::array();
    for(size_t index=0;index<impl->scene.connections.size();++index) {
        const auto &link=impl->scene.connections[index];
        if(link.platform_decks.empty())continue;
        size_t faces=0;for(const auto &deck:link.platform_decks)faces+=deck.size();
        out["moving_platforms"].push_back({{"id",link.source},{"poses",link.points.size()},
            {"faces",faces},{"directed_legs",link.platform_legs.size()},
            {"collision_triangles",link.platform_collision.size()/3}});
    }
    auto allocated=[](const auto &values) { return values.capacity()*sizeof(values[0]); };
    std::size_t graph=allocated(impl->nodes)+allocated(impl->edges)+allocated(impl->bridges)+
        allocated(impl->distances)+allocated(impl->next)+allocated(impl->air_launches)+
        allocated(impl->air_order)+allocated(impl->boundary_points)+allocated(impl->walk_component)+allocated(impl->static_walk_component)+
        (impl->upper_checked.capacity()+7)/8;
    for (const auto &n : impl->nodes)
        graph += allocated(n.triangles) + allocated(n.out) + allocated(n.in) + allocated(n.gates);
    for(const auto &v:impl->boundary_points) graph+=allocated(v);
    for (const auto &e : impl->edges)
        graph += allocated(e.gates);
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
