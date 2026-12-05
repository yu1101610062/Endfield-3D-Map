#pragma once
#include "assets/scene.hpp"
#include "tracking.hpp"
#include "traversal/detector.hpp"
#include "progress.hpp"
#include "mechanisms/state.hpp"
#include <memory>
#include <optional>
namespace endfield_map::navigation {
using assets::Point;
struct Scene {
    std::string id;
    std::uint64_t generation = 0, revision = 0;
    std::vector<assets::NavigationFace> faces;
    std::vector<Point> triangles;
    std::vector<unsigned> owners;
    std::vector<assets::Connection> connections;
    std::vector<assets::SupportPatch> supports;
    assets::Json floors = assets::Json::array();
    std::shared_ptr<const traversal::Surfaces> surfaces;
};
enum class Action { walk, jump, drop, lift, rope, platform, assisted, bridge, activate };
enum class Endpoint { ground, touch, flight, nearby };
inline const char *endpoint_name(Endpoint e) {
    switch (e) {
    case Endpoint::touch: return "touch";
    case Endpoint::flight: return "flight";
    case Endpoint::nearby: return "nearby";
    default: return "ground";
    }
}
enum class Status {
    none,
    unavailable,
    pending,
    other_scene,
    choose_floor,
    no_target_surface,
    airborne,
    no_route,
    ready,
    arrived,
    building,
    approach_only,
    conditions_unconfirmed
};
struct Candidate {
    Point point;
    int face = -1, tier = -1, tier_index = -1;
    bool matches_tier = false;
};
struct Segment {
    Point a, b;
    Action action = Action::walk;
    bool needs_check = false, sprint = false;
    std::uint64_t device = 0;
    std::uint64_t control = 0;
    std::array<std::uint64_t, 2> support_devices{}; // both decks of a jump, including hidden endpoint dependencies
    std::array<int, 2> stops{-1, -1}; // authored lift floor indices, not nearest height ranks
    std::vector<std::uint64_t> gates; // all doors crossed by the body or flight trajectory
    bool state_pending = false; // this segment depends on an unread/unloaded device
    bool manual_puzzle = false; // confirmed conditional form, user completes its puzzle
    std::string manual_action;
    bool manual_transport = false; // a directed call/ride instruction, not a permanent world unlock
};
struct Route {
    Status status = Status::none;
    TrackingTarget target;
    Point origin{}, destination{};
    std::vector<Candidate> candidates;
    std::vector<Segment> segments;
    int selected = -1;
    int floor_selection = -1;
    int start_face = -1, goal_face = -1;
    int approach_face = -1;
    Point approach{};
    float distance = 0;
    bool needs_check = false;
    bool updating = false; // retained reference corridor during an off-route replan
    bool support_pending = false; // preserve corridor while no static floor matches a moving actor
    std::string error;
    std::uint64_t mechanism_revision = 0;
    bool mechanisms_pending = false; // retained reference; current device availability is not confirmed
    std::vector<std::uint64_t> active_supports; // collision phase used by this corridor
    Endpoint endpoint = Endpoint::ground;
    bool target_visible = false, target_search_limited = false;
    Point target_contact{};
    std::vector<Point> final_arc;
    bool final_transition_started = false;
    std::uint64_t armed_transport = 0;
    std::vector<std::uint64_t> completed_transports; // consumed only after actual movement along its ride
};
struct Options {
    bool lazy_validation = true;
    bool gpu = true;
    size_t mechanism_state_limit = 250000;
    size_t mechanism_transition_limit = 12000000;
    bool allow_activation = true; // prefer usable routes on the current graph, then reachable physical controls
    bool allow_unconfirmed = false; // explicitly labelled reference corridor; never opens known closed devices
    bool staged_mechanism_search = true; // yield to route search between geometry batches
    bool mechanism_state_heuristic = true; // relaxed reachable controls, preserving directed gates
    size_t target_flight_limit = 4096; // local collection trajectories, never a world-height cutoff
    size_t candidate_threads = 8; // pure geometry broad phase; graph/state changes stay on the planning worker
};
// Construction, spatial indexing and reverse shortest-path caching run off the game/render thread.
class Planner {
  public:
    explicit Planner(const Scene &, const assets::Cancel &cancel = {}, Options = {}, ProgressSink = {});
    ~Planner();
    Route route(Point player, const TrackingTarget &, int floor_selection = -1);
    void set_cancel(assets::Cancel);
    void set_progress(ProgressSink);
    void set_mechanisms(std::shared_ptr<const mechanisms::Snapshot>);
    size_t node_count() const;
    size_t edge_count() const;
    assets::Json debug_graph() const;
    assets::Json debug_connectivity(int start, int goal) const;
    assets::Json debug_drop(Point from, Point to);
    assets::Json debug_stats() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
const char *action_name(Action);
int select_layer(const Route &, int direction);
} // namespace endfield_map::navigation
