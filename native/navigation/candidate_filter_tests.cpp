#include "candidate_filter.hpp"
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>

using namespace endfield_map;
using namespace endfield_map::navigation;
namespace {
void check(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}
void geometry_tests() {
    traversal::Movement movement;
    check(descending_candidate(movement, {0, 1, 0}, {.1f, 0, 0}), "Reachable drop rejected");
    check(!descending_candidate(movement, {0, .59f, 0}, {1, 0, 0}), "Insufficient drop accepted");
    check(!descending_candidate(movement, {0, 1, 0}, {.09f, 0, 0}), "Vertical-only descent accepted");
    check(!descending_candidate(movement, {0, 1, 0}, {1000, 0, 0}), "Unreachable distance accepted");
    check(!descending_candidate(movement, {INFINITY, 1, 0}, {1, 0, 0}), "Infinite source accepted");
    check(!descending_candidate(movement, {0, 1, 0}, {NAN, 0, 0}), "NaN target accepted");
    for (float drop : {.6f, 1.f, 200.f, 700.f}) {
        const float seconds = std::sqrt(2 * movement.height / movement.gravity) + movement.apex_time +
                              movement.falling_time(movement.height + drop);
        const float reach = movement.reach(traversal::Gait::sprint, seconds);
        check(descending_candidate(movement, {0, drop, 0}, {reach, 0, 0}), "Exact reach boundary rejected");
        check(!descending_candidate(movement, {0, drop, 0}, {reach + .01f, 0, 0}),
              "Beyond reach boundary accepted");
    }
    movement.gravity = 0;
    check(!descending_candidate(movement, {0, 1, 0}, {1, 0, 0}), "Invalid movement accepted");
}
void ordering_and_reuse_tests() {
    CandidateFilter serial(1), parallel(4, 1);
    auto mapper = [](size_t i) {
        std::vector<size_t> kept;
        for (size_t j = 0; j < 23; ++j) if ((i * 23 + j) % 7 == 0) kept.push_back(i * 23 + j);
        if (i % 17 == 0) std::this_thread::yield();
        return kept;
    };
    const auto owner = std::this_thread::get_id();
    auto checkpoint = [&] { check(std::this_thread::get_id() == owner, "Checkpoint escaped owner thread"); };
    for (size_t count : {size_t{0}, size_t{1}, size_t{600}, size_t{9}, size_t{130}})
        check(serial.transform(count, mapper, checkpoint) == parallel.transform(count, mapper, checkpoint),
              "Parallel filter changed source/pair order or leaked previous results");
    CandidateFilter small(4, 4096);
    auto small_result = small.transform(20, [&](size_t i) {
        check(std::this_thread::get_id() == owner, "Small batch spawned workers");
        return i;
    }, checkpoint);
    check(small_result.size() == 20 && small.workers_used() == 1, "Small batch report incorrect");
}
void failure_and_cancel_tests() {
    CandidateFilter pool(4, 1);
    std::atomic<int> active = 0;
    bool caught = false;
    try {
        (void)pool.transform(300, [&](size_t i) {
            struct Guard { std::atomic<int> &value; ~Guard() { --value; } } guard{active};
            ++active;
            if (i == 7) throw std::runtime_error("mapper-failure");
            return i;
        }, [] {});
    } catch (const std::runtime_error &e) { caught = std::string_view(e.what()) == "mapper-failure"; }
    check(caught && active == 0, "Worker exception escaped before active tasks ended");
    auto recovered = pool.transform(100, [](size_t i) { return i * 3; }, [] {});
    check(recovered.back() == 297, "Pool was not reusable after mapper failure");

    // A serial environment cannot concurrently release a waiting mapper. The
    // checkpoint cancellation contract is still checked there before dispatch.
    if (std::thread::hardware_concurrency() > 1) {
        std::atomic<bool> entered = false;
        caught = false;
        try {
            (void)pool.transform(200, [&](size_t i, CandidateFilter::StopToken stop) {
                ++active;
                entered = true;
                while (!stop.stop_requested()) std::this_thread::yield();
                --active;
                return i;
            }, [&] {
                if (entered.load()) throw std::runtime_error("cancelled");
            });
        } catch (const std::runtime_error &e) { caught = std::string_view(e.what()) == "cancelled"; }
        check(caught && active == 0, "Cancellation returned while a mapper was active");
        recovered = pool.transform(5, [](size_t i) { return i; }, [] {});
        check(recovered.back() == 4, "Pool was not reusable after cancellation");
    }
    caught = false;
    try {
        (void)pool.transform(10, [](size_t i) { return i; }, [] { throw std::runtime_error("early-cancel"); });
    } catch (const std::runtime_error &e) { caught = std::string_view(e.what()) == "early-cancel"; }
    check(caught, "Early cancellation did not propagate");
}
} // namespace
int main() {
    try {
        geometry_tests(); ordering_and_reuse_tests(); failure_and_cancel_tests();
        std::cout << "Candidate filter tests passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
