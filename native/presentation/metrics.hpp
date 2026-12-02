#pragma once
#include <array>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <vector>

namespace endfield_map::presentation {
// Bounded, allocation-free recording on presentation threads. Percentiles are
// calculated only by diagnostic callers, never in the game's frame path.
struct TimingSeries {
    std::array<std::atomic<std::uint64_t>, 1024> ns{};
    std::atomic<std::uint64_t> count{0};
    void add(std::uint64_t value) {
        auto i = count.fetch_add(1, std::memory_order_relaxed);
        ns[i % ns.size()].store(value, std::memory_order_relaxed);
    }
    double percentile(double fraction) const {
        std::vector<std::uint64_t> values;
        for (auto &v : ns)
            if (auto n = v.load(std::memory_order_relaxed))
                values.push_back(n);
        if (values.empty())
            return 0;
        std::sort(values.begin(), values.end());
        return values[std::min(values.size() - 1, size_t(fraction * values.size()))] / 1e6;
    }
};
struct TimingScope {
    TimingSeries &series;
    std::chrono::steady_clock::time_point begin = std::chrono::steady_clock::now();
    ~TimingScope() {
        series.add(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - begin)
                .count());
    }
};
} // namespace endfield_map::presentation
