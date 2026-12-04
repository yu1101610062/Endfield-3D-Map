#pragma once
#include "progress.hpp"
#include <condition_variable>
#include <mutex>
#include <chrono>
namespace endfield_map::navigation::test {
// Pause one real indexing operation. Cancellation tests must not depend on
// catching a transient atomic snapshot before a fast CPU query completes.
struct ProgressGate {
    std::mutex mutex;
    std::condition_variable changed;
    bool entered = false, released = false;
    void observe(const Progress &p) {
        if (!p.active || p.phase != "index") return;
        std::unique_lock lock(mutex);
        if (entered) return;
        entered = true;
        changed.notify_all();
        changed.wait_for(lock, std::chrono::seconds(10), [&] { return released; });
    }
    bool wait() {
        std::unique_lock lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(5), [&] { return entered; });
    }
    void release() {
        std::lock_guard lock(mutex);
        released = true;
        changed.notify_all();
    }
    struct Guard {
        ProgressGate &gate;
        ~Guard() { gate.release(); }
    };
};
}
