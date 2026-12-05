#pragma once
#include "win32_raii.hpp"
#include "assets/scene.hpp"
#include "sample_state.hpp"
#include "metrics.hpp"
#include "marker_layout.hpp"
#include "traversal/detector.hpp"
#include "navigation/worker.hpp"
#include "mechanisms/policy.hpp"
#include "mechanisms/support_policy.hpp"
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
    std::vector<assets::Connection> connections;
    std::shared_ptr<const traversal::Surfaces> surfaces;
    std::shared_ptr<const navigation::Scene> navigation;
    std::shared_ptr<const mechanisms::QueryPlan> mechanism_queries;
    mechanisms::SupportQueryPlan support_queries;
};
struct PlanData {
    std::uint64_t generation = 0, revision = 0;
    int tier = -1;
    assets::Image image;
};
struct SceneVisual {
    std::shared_ptr<const SceneData> scene;
    std::shared_ptr<const assets::RenderMesh> mesh;
    std::vector<std::uint64_t> active_supports;
    size_t support_faces = 0;
};
struct RoiFrame {
    SampleState sample;
    std::uint64_t captured_ms = 0;
    assets::Image image;
};
struct SharedState {
    std::atomic<bool> enabled{false};
    std::atomic<std::shared_ptr<const SceneData>> scene;
    std::atomic<std::shared_ptr<const SceneVisual>> visual;
    std::atomic<std::shared_ptr<const PlanData>> plan;
    std::atomic<std::shared_ptr<const std::string>> settings;
    std::atomic<std::shared_ptr<const RoiFrame>> roi;
    std::atomic<bool> needs_roi{false};
    std::atomic<int> visual_tier{-1};
    std::atomic<std::uint64_t> visual_captured{0};
    // Set only by the CPU replay host, never by environment or game data.
    std::atomic<bool> diagnostic_background{false};
    std::atomic<std::uint64_t> drawn_frames{0};
    std::atomic<std::uint64_t> seen_frames{0}, hidden_frames{0};
    std::array<std::atomic<unsigned>, 3> marker_glyphs{}, marker_labels{};
    std::array<std::atomic<unsigned>, 2> drawn_connections{}; // main and detail
    float diagnostic_scale = 1;
    bool diagnostic_overview = false;
    bool diagnostic_replay = false;
    std::atomic<std::shared_ptr<const traversal::Crossing>> diagnostic_crossing;
    std::atomic<std::shared_ptr<const traversal::Assist>> diagnostic_assist;
    std::atomic<bool> diagnostic_nearby{false}, diagnostic_suggestion{false};
    std::atomic<std::shared_ptr<const navigation::Route>> diagnostic_route;
    std::atomic<std::shared_ptr<const mechanisms::Snapshot>> mechanisms;
    std::atomic<std::shared_ptr<const std::vector<mechanisms::Observation>>> mechanism_observations;
    std::atomic<std::shared_ptr<const std::vector<mechanisms::MapVarObservation>>> map_var_observations;
    std::atomic<std::shared_ptr<const std::vector<mechanisms::ResourceObservation>>> resource_observations;
    std::atomic<std::shared_ptr<const navchunks::Snapshot>> navigation_chunks;
    std::atomic<std::shared_ptr<navigation::ProgressChannel>> navigation_progress;
    std::atomic<unsigned> drawn_route_segments{0};
    TimingSeries cpu, cpu_ui;
    std::array<TimingSeries,4> map_time;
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
// The borrowed game handle stays valid until stop() joins the service.
bool start(HANDLE game = nullptr);
void stop();
void publish(const SampleState &);
void publish_roi(std::shared_ptr<const RoiFrame>);
std::filesystem::path settings_path();
} // namespace endfield_map::presentation
