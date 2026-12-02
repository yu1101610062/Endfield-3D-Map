#pragma once
#include "assets/scene.hpp"
#include "sample_state.hpp"
#include "metrics.hpp"
#include "marker_layout.hpp"
#include <atomic>
#include <memory>
#include <mutex>
#include <string>

namespace endfield_map::presentation {
struct SceneData {
    std::uint64_t generation = 0, revision = 0;
    assets::Json metadata;
    assets::RenderMesh mesh;
    std::vector<Marker> markers;
};
struct PlanData {
    std::uint64_t generation = 0, revision = 0;
    int tier = -1;
    assets::Image image;
};
struct RoiFrame {
    SampleState sample;
    std::uint64_t captured_ms = 0;
    assets::Image image;
};
struct SharedState {
    std::atomic<bool> enabled{false};
    std::atomic<std::shared_ptr<const SceneData>> scene;
    std::atomic<std::shared_ptr<const PlanData>> plan;
    std::atomic<std::shared_ptr<const std::string>> settings;
    std::atomic<std::shared_ptr<const RoiFrame>> roi;
    std::atomic<bool> needs_roi{false};
    std::atomic<int> visual_tier{-1};
    std::atomic<std::uint64_t> visual_captured{0};
    // Set only by the native GPU test host, never by environment or game data.
    std::atomic<bool> diagnostic_background{false}, diagnostic_capture{false};
    std::atomic<std::shared_ptr<const assets::Image>> diagnostic_image;
    std::atomic<std::uint64_t> drawn_frames{0};
    std::atomic<std::uint64_t> seen_frames{0}, busy_frames{0}, contended_frames{0}, hidden_frames{0};
    std::atomic<unsigned> backend{0}, worker_pid{0};
    std::array<std::atomic<unsigned>, 3> marker_glyphs{}, marker_labels{};
    float diagnostic_scale = 1;
    TimingSeries cpu, gpu, cpu_context, cpu_ui;
    std::mutex sample_lock, error_lock;
    SampleState sample;
    std::string error;
    SampleState read_sample() {
        std::lock_guard lock(sample_lock);
        return sample;
    }
    void publish(const SampleState &value) {
        std::lock_guard lock(sample_lock);
        sample = value;
    }
    void fail(std::string message) {
        std::lock_guard lock(error_lock);
        error = std::move(message);
    }
    std::string last_error() {
        std::lock_guard lock(error_lock);
        return error;
    }
};
SharedState &state();
bool start();
void stop();
bool maintain();
void publish(const SampleState &);
void publish_roi(std::shared_ptr<const RoiFrame>);
std::filesystem::path settings_path();
} // namespace endfield_map::presentation
