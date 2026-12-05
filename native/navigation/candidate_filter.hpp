#pragma once
#include "traversal/jump.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace endfield_map::navigation {
// Broad phase only: passing this test does not prove collision clearance,
// run-up, support, gate state, or that a navigation edge may be published.
inline bool descending_candidate(const traversal::Movement &movement, assets::Point a, assets::Point b) {
    if (!std::isfinite(a.x) || !std::isfinite(a.y) || !std::isfinite(a.z) ||
        !std::isfinite(b.x) || !std::isfinite(b.y) || !std::isfinite(b.z))
        return false;
    const float drop = a.y - b.y;
    if (!std::isfinite(drop) || drop < .6f)
        return false;
    const float distance = std::hypot(a.x - b.x, a.z - b.z);
    if (!std::isfinite(distance) || distance < .1f)
        return false;
    const float seconds = std::sqrt(2 * movement.height / movement.gravity) + movement.apex_time +
                          movement.falling_time(movement.height + drop);
    if (!std::isfinite(seconds) || seconds < 0)
        return false;
    const float reach = movement.reach(traversal::Gait::sprint, seconds);
    return std::isfinite(reach) && distance <= reach;
}

// One instance belongs to one planning worker. Calls must not overlap and the
// object must outlive its synchronous transform(). Its threads are lazy and
// persist between landings; no threads run until a sufficiently large batch.
// Map only immutable geometry into local results. Graph/cache/stats changes and
// checkpoint/progress callbacks belong on the calling thread after collection.
class CandidateFilter {
public:
    class StopToken {
    public:
        bool stop_requested() const noexcept {
            return stop_ && stop_->load(std::memory_order_relaxed);
        }
    private:
        friend class CandidateFilter;
        explicit StopToken(const std::atomic<bool> *stop) : stop_(stop) {}
        const std::atomic<bool> *stop_;
    };
    explicit CandidateFilter(size_t requested_workers = 8, size_t parallel_threshold = 4096)
        : worker_limit_(std::max<size_t>(1, std::min({requested_workers, size_t{8},
                               size_t{std::max(1u, std::thread::hardware_concurrency())}}))),
          parallel_threshold_(parallel_threshold) {}
    CandidateFilter(const CandidateFilter &) = delete;
    CandidateFilter &operator=(const CandidateFilter &) = delete;
    ~CandidateFilter() { shutdown(); }

    // Mapper(index[, StopToken]) returns a value, usually a small per-source
    // vector of surviving pairs plus its local examined count. Results retain
    // index order, regardless of scheduling. Work hint is the estimated number
    // of inner pairs, not merely the number of sources. Checkpoint may throw to
    // cancel; all workers finish/observe stop before that exception is rethrown.
    template<class Mapper, class Checkpoint>
    auto transform(size_t count, Mapper &&mapper, Checkpoint &&checkpoint, size_t work_hint = 0) {
        using Output = std::remove_cvref_t<decltype(map_one(mapper, size_t{}, StopToken{nullptr}))>;
        static_assert(!std::is_void_v<Output>, "Candidate mapper must return a local result");
        checkpoint();
        workers_used_ = count ? 1 : 0;
        std::vector<Output> result;
        result.reserve(count);
        if (count < 2 || worker_limit_ == 1 || std::max(work_hint, count) < parallel_threshold_) {
            for (size_t i = 0; i < count; ++i) {
                if ((i & 63) == 0) checkpoint();
                result.push_back(map_one(mapper, i, StopToken{nullptr}));
            }
            checkpoint();
            return result;
        }
        std::vector<std::optional<Output>> slots(count);
        ensure_workers();
        {
            std::lock_guard lock(mutex_);
            task_ = [&](size_t i) { slots[i].emplace(map_one(mapper, i, StopToken{&abort_})); };
            count_ = count;
            grain_ = std::clamp(count / (workers_.size() * 8), size_t{1}, size_t{64});
            next_.store(0, std::memory_order_relaxed);
            abort_.store(false, std::memory_order_relaxed);
            error_ = nullptr;
            pending_ = workers_.size();
            workers_used_ = std::min(count, workers_.size());
            ++epoch_;
        }
        wake_.notify_all();
        std::exception_ptr caller_error;
        {
            std::unique_lock lock(mutex_);
            while (pending_) {
                done_.wait_for(lock, std::chrono::milliseconds(10), [&] { return pending_ == 0; });
                lock.unlock();
                if (!caller_error) {
                    try { checkpoint(); }
                    catch (...) {
                        caller_error = std::current_exception();
                        abort_.store(true, std::memory_order_relaxed);
                    }
                }
                lock.lock();
            }
            task_ = {};
            if (!caller_error) caller_error = error_;
        }
        if (caller_error) std::rethrow_exception(caller_error);
        checkpoint();
        for (auto &slot : slots) result.push_back(std::move(slot.value()));
        return result;
    }
    // Upper bound on concurrent mapper calls in the most recent batch.
    size_t workers_used() const noexcept { return workers_used_; }

private:
    template<class Mapper>
    static decltype(auto) map_one(Mapper &mapper, size_t index, StopToken stop) {
        if constexpr (std::is_invocable_v<Mapper &, size_t, StopToken>)
            return std::invoke(mapper, index, stop);
        else
            return std::invoke(mapper, index);
    }
    void ensure_workers() {
        if (!workers_.empty()) return;
        try {
            for (size_t i = 0; i < worker_limit_; ++i)
                workers_.emplace_back([this] { worker(); });
        } catch (...) {
            shutdown();
            stopping_ = false;
            throw;
        }
    }
    void shutdown() noexcept {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        for (auto &thread : workers_) if (thread.joinable()) thread.join();
        workers_.clear();
    }
    void worker() noexcept {
        size_t seen = 0;
        for (;;) {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [&] { return stopping_ || epoch_ != seen; });
            if (stopping_) return;
            seen = epoch_;
            const auto count = count_, grain = grain_;
            lock.unlock();
            try {
                while (!abort_.load(std::memory_order_relaxed)) {
                    const auto begin = next_.fetch_add(grain, std::memory_order_relaxed);
                    if (begin >= count) break;
                    const auto end = std::min(count, begin + grain);
                    for (auto i = begin; i < end; ++i) {
                        if (abort_.load(std::memory_order_relaxed)) break;
                        task_(i);
                    }
                }
            } catch (...) {
                std::lock_guard error_lock(mutex_);
                if (!error_) error_ = std::current_exception();
                abort_.store(true, std::memory_order_relaxed);
            }
            lock.lock();
            --pending_;
            lock.unlock();
            done_.notify_one();
        }
    }
    size_t worker_limit_, parallel_threshold_, workers_used_ = 0;
    std::vector<std::thread> workers_;
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::function<void(size_t)> task_;
    std::atomic<size_t> next_{0};
    std::atomic<bool> abort_{false};
    std::exception_ptr error_;
    size_t epoch_ = 0, pending_ = 0, count_ = 0, grain_ = 1;
    bool stopping_ = false;
};
} // namespace endfield_map::navigation
