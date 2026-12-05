#pragma once
#include "planner.hpp"
#include "sample_state.hpp"
#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>
namespace endfield_map::navigation {
struct ProgressChannel {
    std::atomic<std::shared_ptr<const Progress>> latest;
    std::atomic<std::shared_ptr<const assets::Json>> history; // last 32 query triggers, retained after tracking ends
};
class Worker {
  public:
    explicit Worker(Options options = {}, ProgressSink observer = {})
        : options(options), observer(std::move(observer)) {}
    ~Worker();
    void reset();
    void cancel_current();
    std::shared_ptr<ProgressChannel> progress_channel() const {
        return channel;
    }
    std::shared_ptr<const Route> submit(std::shared_ptr<const Scene>, const SampleState &,
                                        int floor_selection,
                                        std::shared_ptr<const mechanisms::Snapshot> = {});

  private:
    Options options;
    ProgressSink observer;
    struct Input {
        std::shared_ptr<const Scene> scene;
        SampleState sample;
        int offset;
        std::uint64_t epoch;
        std::shared_ptr<const mechanisms::Snapshot> mechanisms;
    };
    std::mutex mutex;
    std::condition_variable wake;
    std::thread background;
    std::atomic<std::uint64_t> epoch{0};
    std::atomic<bool> stopping{false};
    bool dirty = false;
    bool suppressed = false;
    bool running = false;
    std::uint64_t off_route_since = 0, queries = 0, follow_updates = 0;
    std::uint64_t support_retry_ms = 0;
    std::string reason = "initial";
    std::uint64_t restarts = 0;
    std::uint64_t reason_device = 0;
    std::shared_ptr<ProgressChannel> channel = std::make_shared<ProgressChannel>();
    std::optional<Input> latest;
    std::shared_ptr<const Route> result;
    std::uint64_t result_ms = 0;
    void run();
};
} // namespace endfield_map::navigation
