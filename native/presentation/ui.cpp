#include "ui.hpp"
#include <cfloat>

namespace endfield_map::presentation {
namespace {
ImU32 ink(float a = 1) {
    return IM_COL32(210, 218, 218, int(a * 255));
}
ImU32 yellow(float a = 1) {
    return IM_COL32(237, 226, 82, int(a * 255));
}
ImVec2 vec(std::array<float, 2> p) {
    return {p[0], p[1]};
}
void outline(ImDrawList *d, Rect r, ImU32 c) {
    d->AddRect({r.x, r.y}, {r.x + r.w, r.y + r.h}, c, 0, 0, 1);
}
} // namespace
Ui::Ui(HWND hwnd) : window(hwnd) {
    IMGUI_CHECKVERSION();
    context = ImGui::CreateContext();
    activate();
    auto &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    io.UserData = this;
    wchar_t windows[32768]{};
    auto n = GetWindowsDirectoryW(windows, 32768);
    if (n && n < 32768) {
        auto font = assets::utf8(std::filesystem::path(windows) / L"Fonts" / L"msyh.ttc");
        io.Fonts->AddFontFromFileTTF(font.c_str(), 13.f);
    }
    if (io.Fonts->Fonts.empty())
        io.Fonts->AddFontDefault();
    ImGui::StyleColorsDark();
    auto &style = ImGui::GetStyle();
    style.WindowRounding = 0;
    style.FrameRounding = 0;
    style.WindowBorderSize = 1;
    style.WindowPadding = {10, 9};
    style.ItemSpacing = {7, 5};
    style.FramePadding = {7, 3};
    style.Colors[ImGuiCol_WindowBg] = {.04f, .06f, .065f, .14f};
    style.Colors[ImGuiCol_Border] = {.7f, .76f, .76f, .4f};
    style.Colors[ImGuiCol_Button] = {.15f, .19f, .19f, .55f};
    style.Colors[ImGuiCol_ButtonHovered] = {.6f, .6f, .16f, .65f};
    style.Colors[ImGuiCol_CheckMark] = {.93f, .89f, .32f, 1};
    style.Colors[ImGuiCol_SliderGrab] = style.Colors[ImGuiCol_CheckMark];
    try {
        auto p = settings_path();
        if (std::filesystem::is_regular_file(p)) {
            auto j = assets::Json::parse(assets::read_file(p, 65536));
            opacity = std::clamp(j.value("opacity", .85f), .25f, 1.f);
            scale = std::clamp(j.value("scale", 1.f), .6f, 1.8f);
            locked = j.value("locked", true);
            views = j.value("views", 7u) & 7;
            if (!views)
                views = 7;
            bounds.x = j.value("x", -1.f);
            bounds.y = j.value("y", 30.f);
            auto q = j.value("orientation", std::array<float, 4>{1, 0, 0, 0});
            orbit.orientation = normalized({q[0], q[1], q[2], q[3]});
            orbit.zoom = std::clamp(j.value("zoom", 1.f), .5f, 4.f);
        }
    } catch (const std::exception &) {
    }
    if (state().diagnostic_background) {
        scale = state().diagnostic_scale;
        opacity = .85f;
        views = 7;
        locked = true;
        bounds = {};
    }
    previous = std::chrono::steady_clock::now();
    install_input(hwnd);
}
Ui::~Ui() {
    set_input_regions(false, true, {}, {});
    activate();
    ImGui::DestroyContext(context);
}
void Ui::activate() {
    ImGui::SetCurrentContext(context);
}
void Ui::map_callback(const ImDrawList *, const ImDrawCmd *command) {
    auto *ui = static_cast<Ui *>(ImGui::GetIO().UserData);
    ui->gpu->draw_map(*static_cast<const DrawPass *>(command->UserCallbackData));
}
void Ui::panel(const char *title, Rect rect, const View &view, int mode,
               std::shared_ptr<const SceneData> scene, const SampleState &sample, ImTextureID texture) {
    auto *draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled({rect.x, rect.y}, {rect.x + rect.w, rect.y + rect.h},
                        IM_COL32(9, 17, 20, int(opacity * 30)));
    draw->PushClipRect({rect.x, rect.y}, {rect.x + rect.w, rect.y + rect.h}, true);
    if (mode == 1 && texture && scene->metadata.value("has_plan", false)) {
        const auto &b = scene->metadata.at("config").at("basic");
        auto lo = b.at("worldRectLeftBottom"), hi = b.at("worldRectRightTop");
        bool inverse = b.value("needInverseXZ", false);
        float x0 = lo.at("x"), z0 = lo.at("y"), x1 = hi.at("x"), z1 = hi.at("y");
        Point lt = inverse ? Point{-z1, view.center.y, x0} : Point{x0, view.center.y, z1},
              rb = inverse ? Point{-z0, view.center.y, x1} : Point{x1, view.center.y, z0};
        draw->AddImage(texture, vec(view.project(lt)), vec(view.project(rb)), {0, 0}, {1, 1},
                       IM_COL32(255, 255, 255, int(opacity * 255)));
    } else if (!scene->mesh.triangles.empty()) {
        auto &pass = passes[mode];
        pass = {view, bounds, mode, opacity};
        draw->AddCallback(map_callback, &pass);
        draw->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
    }
    markers(draw, view, mode, *scene, sample);
    auto xy = view.project({sample.x, sample.y, sample.z});
    draw->AddCircleFilled(vec(xy), 5, IM_COL32(8, 10, 8, 220));
    draw->AddCircleFilled(vec(xy), 2.7f, yellow());
    draw->AddCircle(vec(xy), 7, yellow(.45f), 0, 1);
    draw->PopClipRect();
    outline(draw, rect, ink(.28f));
    draw->AddText({rect.x + 8, rect.y + 6}, ink(.8f), title);
    if (mode == 0 && !locked)
        draw->AddText({rect.x + 8, rect.y + rect.h - 20}, ink(.6f), "左键旋转 · 右键平移 · 滚轮缩放");
}
Frame Ui::frame(unsigned width, unsigned height, Gpu &renderer, const char *backend) {
    activate();
    gpu = &renderer;
    auto &shared = state();
    auto sample = shared.read_sample();
    auto scene = shared.scene.load();
    auto plan = shared.plan.load();
    auto now = std::chrono::steady_clock::now();
    auto &io = ImGui::GetIO();
    io.DisplaySize = {float(width), float(height)};
    io.DisplayFramebufferScale = {1, 1};
    io.DeltaTime = std::clamp(std::chrono::duration<float>(now - previous).count(), .001f, .1f);
    previous = now;
    const bool foreground = GetForegroundWindow() == window || shared.diagnostic_background;
    for (unsigned i = 0; i < 3; ++i) {
        int key = i == 0 ? VK_DIVIDE : i == 1 ? VK_ADD : VK_SUBTRACT;
        bool down = (GetAsyncKeyState(key) & 0x8000) != 0;
        if (foreground && down && !keys[i]) {
            if (!i)
                hidden = !hidden;
            else
                opacity = std::clamp(opacity + (i == 1 ? .05f : -.05f), .25f, 1.f);
        }
        keys[i] = down;
    }
    bool shown = shared.enabled && foreground && !IsIconic(window) && !hidden && sample.valid &&
                 sample.main_hud != 0 && GetTickCount64() - sample.received_ms <= 700;
    bool cursor = shown && cursor_available(window);
    POINT mouse{};
    GetCursorPos(&mouse);
    ScreenToClient(window, &mouse);
    io.AddMousePosEvent(cursor ? float(mouse.x) : -FLT_MAX, cursor ? float(mouse.y) : -FLT_MAX);
    bool allowed = cursor && (!locked || Rect{bounds.x + bounds.w - 133, bounds.y + 6, 63, 26}.contains(
                                             float(mouse.x), float(mouse.y)));
    io.AddMouseButtonEvent(0, allowed && (GetAsyncKeyState(VK_LBUTTON) & 0x8000));
    io.AddMouseButtonEvent(1, allowed && !locked && (GetAsyncKeyState(VK_RBUTTON) & 0x8000));
    const float wheel = take_wheel();
    ImGui::NewFrame();
    Frame result;
    result.scene = scene;
    if (!shown) {
        shared.hidden_frames.fetch_add(1);
        set_input_regions(false, true, {}, {});
        rotating = panning = false;
        ImGui::Render();
        return result;
    }
    for (unsigned i = 0; i < 3; ++i) {
        shared.marker_glyphs[i] = 0;
        shared.marker_labels[i] = 0;
    }
    if (scene && scene->generation != sample.generation)
        scene.reset();
    if (generation != sample.generation || scene_id != sample.scene) {
        generation = sample.generation;
        scene_id = sample.scene;
        orbit.initialized = false;
    }
    Point player{sample.x, sample.y, sample.z};
    orbit.observe(player);
    float w = std::min(float(width) - 20, 900 * scale), h = std::min(float(height) - 20, 610 * scale);
    w = std::max(320.f, w);
    h = std::max(230.f, h);
    if (!last_width) {
        if (bounds.x <= 0)
            bounds.x = float(width) - w - 24;
        bounds.y = std::max(16.f, bounds.y);
    }
    bounds.x = std::clamp(bounds.x, 0.f, std::max(0.f, float(width) - w));
    bounds.y = std::clamp(bounds.y, 0.f, std::max(0.f, float(height) - h));
    bounds.w = w;
    bounds.h = h;
    ImGui::SetNextWindowPos({bounds.x, bounds.y}, !last_width || last_width != width || last_height != height
                                                      ? ImGuiCond_Always
                                                      : ImGuiCond_Once);
    ImGui::SetNextWindowSize({w, h}, ImGuiCond_Always);
    auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar |
                 ImGuiWindowFlags_NoBringToFrontOnFocus;
    if (locked)
        flags |= ImGuiWindowFlags_NoMove;
    ImGui::Begin("END FIELD // MAP", nullptr, flags);
    ImGui::TextColored({.93f, .89f, .32f, .95f}, "%s",
                       scene ? scene->metadata.value("display_name", scene_id).c_str() : scene_id.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("/  STRUCTURE");
    ImGui::SameLine(w - 133);
    if (ImGui::Button(locked ? "锁定" : "解锁", {58, 23})) {
        locked = !locked;
        settings = false;
    }
    Rect lock_button{ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y, ImGui::GetItemRectSize().x,
                     ImGui::GetItemRectSize().y};
    ImGui::SameLine();
    ImGui::BeginDisabled(locked);
    if (ImGui::Button("设置", {55, 23}))
        settings = !settings;
    float header = 45;
    if (settings) {
        ImGui::SetNextItemWidth(w * .28f);
        float percent = opacity * 100;
        if (ImGui::SliderFloat("透明度", &percent, 25, 100, "%.0f%%"))
            opacity = percent * .01f;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(w * .28f);
        float size = scale * 100;
        if (ImGui::SliderFloat("窗口大小", &size, 60, 180, "%.0f%%"))
            scale = size * .01f;
        for (auto [bit, label] : {std::pair{1u, "俯视"}, {2u, "立体"}, {4u, "剖面"}}) {
            bool checked = (views & bit) != 0;
            ImGui::BeginDisabled(checked && (views & ~bit) == 0);
            if (ImGui::Checkbox(label, &checked)) {
                if (checked)
                    views |= bit;
                else
                    views &= ~bit;
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
        }
        ImGui::TextDisabled("小键盘 / 隐藏整个窗口");
        header = 103;
    }
    ImGui::EndDisabled();
    auto window_pos = ImGui::GetWindowPos();
    bounds.x = window_pos.x;
    bounds.y = window_pos.y;
    Rect content{bounds.x + 10, bounds.y + header, w - 20, h - header - 10};
    unsigned available = scene ? ((scene->metadata.value("has_plan", false) ? 1u : 0u) |
                                  (!scene->mesh.triangles.empty() ? 7u : 0u))
                               : 7u;
    unsigned active = (views & available) ? views & available : (available & (~available + 1));
    std::array<Rect, 3> rects{}; // plan, iso, section
    if (active == 7) {
        rects[0] = {content.x, content.y, content.w * .44f - 4, content.h};
        rects[1] = {content.x + content.w * .44f + 4, content.y, content.w * .56f - 4, content.h * .56f - 4};
        rects[2] = {rects[1].x, content.y + content.h * .56f + 4, rects[1].w, content.h * .44f - 4};
    } else {
        int count = std::popcount(active), at = 0;
        for (unsigned i = 0; i < 3; ++i)
            if (active & (1u << i)) {
                rects[i] = count == 1 ? content
                                      : Rect{content.x + (content.w + 8) * at / count, content.y,
                                             (content.w - 8) / count, content.h};
                ++at;
            }
    }
    const float density = std::sqrt(std::max(320.f, w) / 900.f) * 1.3f;
    auto iso = View{rects[1], iso_basis(orbit.orientation), orbit.center, density * orbit.zoom, 2000};
    bool over_iso = !locked && cursor && rects[1].w > 0 && rects[1].contains(float(mouse.x), float(mouse.y));
    if (rects[1].w > 0 && !locked) {
        ImGui::SetCursorScreenPos({rects[1].x, rects[1].y});
        ImGui::InvisibleButton("model-gesture", {rects[1].w, rects[1].h},
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
        if (over_iso && ImGui::IsMouseDoubleClicked(0)) {
            orbit.orientation = {};
            orbit.zoom = 1;
            orbit.center = player;
            rotating = panning = false;
        } else if (over_iso && ImGui::IsMouseClicked(0)) {
            rotating = true;
            drag_start = mouse;
            drag_orientation = orbit.orientation;
        }
        if (over_iso && ImGui::IsMouseClicked(1)) {
            panning = true;
            drag_start = mouse;
            pan_start = orbit.center;
        }
        if (rotating && ImGui::IsMouseDown(0))
            orbit.orientation = drag_rotation(drag_orientation, float(mouse.x - drag_start.x),
                                              float(mouse.y - drag_start.y), rects[1].w, rects[1].h);
        else
            rotating = false;
        if (panning && ImGui::IsMouseDown(1)) {
            iso.center = pan_start;
            iso.pan(float(mouse.x - drag_start.x), float(mouse.y - drag_start.y));
            orbit.center = iso.center;
        } else
            panning = false;
    } else
        rotating = panning = false;
    iso.center = orbit.center;
    iso.basis = iso_basis(orbit.orientation);
    if (wheel && !locked && cursor) {
        if (over_iso) {
            auto next = std::clamp(orbit.zoom * std::pow(1.12f, wheel), .5f, 4.f);
            iso.zoom_at(float(mouse.x), float(mouse.y), next / orbit.zoom);
            orbit.center = iso.center;
            orbit.zoom = next;
        } else if (bounds.contains(float(mouse.x), float(mouse.y)))
            scale = std::clamp(scale + wheel * .05f, .6f, 1.8f);
    }
    if (scene) {
        const auto config = scene->metadata.find("config");
        const bool inverse = config != scene->metadata.end() && config->contains("basic") &&
                             config->at("basic").value("needInverseXZ", false);
        auto top =
            View{rects[0],
                 inverse ? Basis{{0, 0, 1}, {-1, 0, 0}, {0, 1, 0}} : Basis{{1, 0, 0}, {0, 0, 1}, {0, 1, 0}},
                 player, density, 2000};
        auto section = View{rects[2], {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, player, density * 1.4f, 2000};
        ImTextureID texture = 0;
        if (plan && plan->generation == generation)
            texture = renderer.plan_texture(plan);
        if (active & 1)
            panel("俯视", rects[0], top, 1, scene, sample, texture);
        if (active & 2)
            panel("立体结构", rects[1], iso, 0, scene, sample, 0);
        if (active & 4)
            panel("纵向剖面", rects[2], section, 2, scene, sample, 0);
    } else {
        ImGui::SetCursorScreenPos({content.x + 12, content.y + 12});
        ImGui::TextDisabled("正在读取游戏地图…");
        auto error = shared.last_error();
        if (!error.empty())
            ImGui::TextWrapped("%s", error.c_str());
    }
    ImGui::End();
    set_input_regions(true, locked, bounds, lock_button);
    last_width = float(width);
    last_height = float(height);
    auto q = orbit.orientation;
    std::array<float, 12> preferences{opacity,    scale, float(locked), float(views), bounds.x, bounds.y,
                                      orbit.zoom, q.w,   q.x,           q.y,          q.z,      1};
    if (preferences != saved_preferences && !shared.diagnostic_background) {
        saved_preferences = preferences;
        assets::Json settings_json = {{"opacity", opacity}, {"scale", scale},
                                      {"locked", locked},   {"views", views},
                                      {"x", bounds.x},      {"y", bounds.y},
                                      {"zoom", orbit.zoom}, {"orientation", {q.w, q.x, q.y, q.z}}};
        shared.settings.store(std::make_shared<const std::string>(settings_json.dump()));
    }
    ImGui::Render();
    result.draw = ImGui::GetDrawData();
    result.rect = bounds;
    result.visible = true;
    result.scene = scene;
    // The render target is only the map window's rectangle, not a full game frame.
    result.draw->DisplayPos = {bounds.x, bounds.y};
    result.draw->DisplaySize = {bounds.w, bounds.h};
    return result;
}
} // namespace endfield_map::presentation
