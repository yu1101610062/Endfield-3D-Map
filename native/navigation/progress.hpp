#pragma once
#include "tracking.hpp"
#include "assets/binary.hpp"
#include <functional>
#include <string>
namespace endfield_map::navigation {
struct Progress {
    TrackingTarget target{};
    std::uint64_t generation = 0, request = 0, restarts = 0, updated_ms = 0;
    bool active = false, cancelled = false;
    std::string phase = "idle", backend = "CPU", fallback;
    double elapsed_ms = 0, collision_ms = 0, search_ms = 0, gpu_ms = 0, gpu_wait_ms = 0;
    std::uint64_t pairs = 0, launches_done = 0, launches_total = 0, edges = 0;
    std::uint64_t validated = 0, rejected = 0, rays = 0, gpu_batches = 0;
    std::uint64_t queries = 0, follow_updates = 0;
    std::uint64_t broadphase_passed = 0;
    std::uint64_t mechanism_searches = 0, mechanism_labels = 0, mechanism_transitions = 0;
    std::uint64_t mechanism_state_limit = 0, mechanism_transition_limit = 0;
    std::uint64_t mechanism_reverse_checks = 0;
    std::string mechanism_limit;
    bool reference_search = false;
    size_t candidate_workers = 1;
    std::string reason;
};
using ProgressSink = std::function<void(const Progress &)>;
assets::Json progress_json(const Progress &);
std::string progress_text(const Progress &);
} // namespace endfield_map::navigation
