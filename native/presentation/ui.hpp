#pragma once
#include "state.hpp"
#include "view.hpp"
#include "auto_camera/worker.hpp"
#include "win32_raii.hpp"
#include <imgui.h>
#include <array>
#include <chrono>

namespace endfield_map::presentation {
struct DrawPass {
    View view;
    Rect target;
    int mode = 0;
    float opacity = 1;
    std::shared_ptr<const auto_camera::FloorPatch> floor_patch;
};
inline constexpr ImTextureID plan_id = 1;
struct Input {
    POINT mouse{};
    bool foreground = false, cursor = false;
    float wheel = 0;
};
struct Frame {
    ImDrawData *draw = nullptr;
    Rect rect;
    std::shared_ptr<const SceneData> scene;
    std::shared_ptr<const assets::RenderMesh> mesh;
    std::shared_ptr<const PlanData> plan;
    Rect button;
    bool visible = false, locked = true;
};
class Ui {
    ImGuiContext *context = nullptr;
    float opacity = .85f, scale = 1;
    bool locked = true, settings = false, hidden = false;
    unsigned views = 7;
    Rect bounds;
    Orbit orbit;
    auto_camera::Worker camera_worker;
    std::shared_ptr<const assets::RenderMesh> render_mesh;
    traversal::Detector detector;
    navigation::Worker navigation_worker{[] { navigation::Options o; o.allow_unconfirmed=true; return o; }()};
    std::shared_ptr<const navigation::Route> route;
    TrackingTarget navigation_target;
    int target_floor_selection = -1;
    bool floor_up_held = false, floor_down_held = false;
    void draw_navigation(ImDrawList *, const View &, int mode, const SceneData &);
    void draw_crossing(ImDrawList *, const View &, int mode);
    auto_camera::Pose camera_pose;
    std::shared_ptr<const auto_camera::FloorPatch> floor_patch;
    std::shared_ptr<const auto_camera::FloorColumn> floor_column;
    auto_camera::Inspection inspection, inset_zoom;
    auto_camera::DetailFollow detail_follow;
    bool automatic = true, camera_active = false;
    std::string scene_id;
    std::uint64_t generation = 0;
    std::array<bool, 3> keys{};
    POINT drag_start{};
    Quaternion drag_orientation;
    Point pan_start;
    bool rotating = false, panning = false;
    float last_width = 0, last_height = 0;
    std::array<DrawPass, 4> passes;
    std::array<MarkerLayout, 3> marker_layouts;
    std::vector<Rect> guide_labels;
    struct MarkerLabel {
        Rect rect;
        std::string text;
        size_t entry;
    };
    std::array<std::vector<MarkerLabel>, 3> marker_names;
    std::array<float, 12> saved_preferences{};
    std::chrono::steady_clock::time_point previous;
    void panel(const char *, Rect, const View &, int, std::shared_ptr<const SceneData>, const SampleState &,
               ImTextureID);
    void markers(ImDrawList *, const View &, int, const SceneData &, const SampleState &);
    void structure_guides(ImDrawList *, const View &, Point player);
    void draw_connections(ImDrawList *, const View &, int mode, const SceneData &, Point player);

  public:
    Ui();
    ~Ui();
    Ui(const Ui &) = delete;
    Ui &operator=(const Ui &) = delete;
    void activate();
    Frame frame(unsigned width, unsigned height, const Input &);
    static void map_callback(const ImDrawList *, const ImDrawCmd *);
};
} // namespace endfield_map::presentation
