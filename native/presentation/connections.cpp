#include "ui.hpp"
#include "auto_camera/connections.hpp"
#include "structure.hpp"
#include <cstdio>

namespace endfield_map::presentation {
namespace {
// Fixed screen-space strokes keep short controls legible at any zoom.
void segment(ImDrawList *draw, Rect clip, ScreenPoint a, ScreenPoint b, ImU32 color, float width,
             float dash = 0, bool arrow = false) {
    if (!clip_guide(clip, a, b))
        return;
    float dx = b[0] - a[0], dy = b[1] - a[1], len = std::hypot(dx, dy);
    if (len < .1f)
        return;
    dx /= len;
    dy /= len;
    auto at = [&](float t, float offset = 0.f) {
        return ImVec2{a[0] + t * dx - offset * dy, a[1] + t * dy + offset * dx};
    };
    auto stroke = [&](float start, float end) {
        draw->AddLine(at(start), at(end), IM_COL32(7, 18, 25, int((color >> IM_COL32_A_SHIFT) * .65f)),
                      width + 2);
        draw->AddLine(at(start), at(end), color, width);
    };
    if (dash > 0) {
        for (float i = 0; i < len; i += dash + 3)
            stroke(i, std::min(i + dash, len));
    } else
        stroke(0, len);
    if (arrow && len > 9)
        draw->AddTriangleFilled(at(len - 1), at(len - 8, 4), at(len - 8, -4), color);
}
bool overlaps(Rect a, Rect b) {
    return a.x < b.x + b.w && a.x + a.w > b.x && a.y < b.y + b.h && a.y + a.h > b.y;
}
} // namespace

void Ui::draw_connections(ImDrawList *draw, const View &view, int mode, const SceneData &scene,
                          Point player) {
    const bool detail = mode == 3;
    const auto observations = state().mechanisms.load();
    const auto observation_time = GetTickCount64();
    const bool observations_current = observations && !observations->stale &&
        observations->generation == scene.generation && observations->scene == scene_id &&
        observation_time >= observations->received_ms && observation_time - observations->received_ms <= 6500;
    auto availability = [&](std::uint64_t id) {
        std::optional<mechanisms::Availability> value;
        if (observations_current)
            for (const auto &device : observations->devices)
                if (device.id == id) {
                    if (value && *value != device.availability)
                        return mechanisms::Availability::unknown;
                    value = device.availability;
                }
        return value.value_or(mechanisms::Availability::unknown);
    };
    auto state_label = [](mechanisms::Availability value) {
        switch (value) {
        case mechanisms::Availability::open: return "已开启";
        case mechanisms::Availability::closed: return "未开启";
        case mechanisms::Availability::blocked: return "当前不可用";
        default: return "状态未知";
        }
    };
    auto rect = view.rect;
    auto inset = auto_camera::inset_rect(rect);
    auto mouse = ImGui::GetIO().MousePos;
    bool inspect = !detail && !locked && rect.contains(mouse.x, mouse.y) && !inset.contains(mouse.x, mouse.y);
    const assets::Connection *nearest = nullptr;
    float nearest_distance = detail ? 13.f : 35.f;
    const assets::Connection *hovered = nullptr;
    float hover_distance = 10;
    for (auto &link : scene.connections) {
        if (inspect) {
            auto test = [&](Point p) {
                auto xy = view.project(p);
                float d = std::hypot(xy[0] - mouse.x, xy[1] - mouse.y);
                if (d < hover_distance) {
                    hover_distance = d;
                    hovered = &link;
                }
            };
            for (auto p : link.points)
                test(p);
            for (auto &b : link.buttons)
                test(b.position);
        }
        float distance = auto_camera::connection_distance(link, player);
        if (distance < nearest_distance) {
            nearest_distance = distance;
            nearest = &link;
        }
    }
    const auto *highlight = hovered ? hovered : nearest;
    auto feet = view.project(player);
    auto label = [&](ScreenPoint p, const char *text, ImU32 color) {
        auto *font = ImGui::GetFont();
        float w = font->CalcTextSizeA(12, 1000, 0, text).x + 10, h = 18;
        if (rect.w < w + 8 || rect.h < h + 50)
            return;
        p[0] = std::clamp(p[0], rect.x + 4, rect.x + rect.w - 4);
        p[1] = std::clamp(p[1], rect.y + 24, rect.y + rect.h - 25);
        for (float dy : {-h - 6, 6.f, -h - 24, 24.f})
            for (float dx : {11.f, -w - 11}) {
                Rect box{p[0] + dx, p[1] + dy, w, h};
                if (box.x < rect.x + 3 || box.x + w > rect.x + rect.w - 3 || box.y < rect.y + 21 ||
                    box.y + h > rect.y + rect.h - 20 || overlaps(box, inset) ||
                    overlaps(box, {feet[0] - 14, feet[1] - 14, 28, 28}) ||
                    std::any_of(guide_labels.begin(), guide_labels.end(),
                                [&](Rect g) { return overlaps(box, g); }))
                    continue;
                guide_labels.push_back(box);
                draw->AddRectFilled({box.x, box.y}, {box.x + w, box.y + h},
                                    IM_COL32(7, 20, 27, int(230 * opacity)), 4);
                draw->AddText(font, 12, {box.x + 5, box.y + 3}, color, text);
                return;
            }
    };
    unsigned drawn = 0;
    auto render = [&](const assets::Connection &link, bool focus) {
        if (link.kind == "door")
            return; // blockers are navigation dependencies, not device travel lines
        const auto initial_vertices = draw->VtxBuffer.Size;
        float proximity =
            focus ? 1.f : std::clamp(1.f - auto_camera::connection_distance(link, player) / 55.f, 0.f, 1.f);
        int alpha = int(opacity * (focus ? 255 : 158 + 60 * proximity));
        float width = focus ? (detail ? 1.6f : 2.5f) : 1.35f + .5f * proximity;
        auto amber = IM_COL32(255, 192, 85, alpha);
        auto color = link.kind == "control"  ? amber
                     : link.kind == "lift"   ? IM_COL32(116, 196, 255, alpha)
                     : link.kind == "jump"   ? IM_COL32(113, 255, 169, alpha)
                     : link.kind == "bridge" ? IM_COL32(225, 160, 255, alpha)
                                             : IM_COL32(101, 239, 240, alpha);
        const auto device_state = availability(link.kind == "control" ? link.target : link.source);
        if (device_state == mechanisms::Availability::closed)
            color = amber;
        else if (device_state == mechanisms::Availability::blocked)
            color = IM_COL32(255, 116, 99, alpha);
        else if (device_state == mechanisms::Availability::unknown)
            color = IM_COL32(180, 187, 200, alpha);
        auto visible = [&](Point p) { return !detail || std::abs(p.y - view.center.y) <= view.height_band; };
        auto node = [&](Point p, bool button) {
            auto [x, y] = view.project(p);
            if (!visible(p) || !rect.contains(x, y))
                return;
            float r = detail ? 3.5f : focus ? 6.f : 3.5f;
            if (button) {
                draw->AddQuad({x - r, y}, {x, y - r}, {x + r, y}, {x, y + r}, amber, focus ? 2.f : 1.5f);
            } else if (!focus) {
                draw->AddCircle({x, y}, r, color, 10, 1.5f);
            } else {
                draw->AddCircle({x, y}, r, IM_COL32(8, 19, 24, 185), 16, 4);
                draw->AddCircle({x, y}, r, color, 16, 2);
            }
        };
        auto first = link.points.front(), last = link.points.back();
        auto a = view.project(first), b = view.project(last);
        if (link.kind == "bridge") {
            // Only an observed open deck receives a solid outline. Closed and
            // unknown geometry stays a conditional outline, not physical proof.
            for (const auto &face : link.deck)
                for (unsigned j = 0; j < face.count; ++j) {
                    if (face.neighbours[j] >= 0)
                        continue;
                    auto p = face.points[j], q = face.points[(j + 1) % face.count];
                    if (detail && !visible(p) && !visible(q) &&
                        (p.y - view.center.y) * (q.y - view.center.y) > 0)
                        continue;
                    segment(draw, rect, view.project(p), view.project(q), color, width,
                            device_state == mechanisms::Availability::open ? 0.f : 5.f);
                }
        } else if (link.kind == "jump") {
            // Only the destination is authored. The curve is a direction cue,
            // never a prediction of the character's flight or landing.
            auto mid = mul(add(first, last), .5f);
            mid.y = std::max(first.y, last.y) +
                    std::clamp(auto_camera::length(sub(last, first)) * .32f, 3.f, 12.f);
            auto curve = [&](float t) {
                return add(add(mul(first, (1 - t) * (1 - t)), mul(mid, 2 * t * (1 - t))), mul(last, t * t));
            };
            ScreenPoint prev = a;
            for (int j = 1; j <= 16; ++j) {
                auto p = curve(j / 16.f);
                auto next = view.project(p);
                if (visible(p) && (j % 2 || j == 16))
                    segment(draw, rect, prev, next, color, width);
                prev = next;
            }
            // Put the arrow on the long part of the arc, clear of the landing ring.
            if (visible(curve(.5f)))
                segment(draw, rect, view.project(curve(.30f)), view.project(curve(.50f)), color, width, 0,
                        true);
        } else {
            for (size_t j = 1; j < link.points.size(); ++j) {
                auto p = link.points[j - 1], q = link.points[j];
                if (detail && !visible(p) && !visible(q) && (p.y - view.center.y) * (q.y - view.center.y) > 0)
                    continue;
                bool control = link.kind == "control";
                segment(draw, rect, view.project(p), view.project(q), color, width, control ? 5.f : 0.f,
                        control);
            }
        }
        for (auto &button : link.buttons) {
            if (!visible(button.position))
                continue;
            segment(draw, rect, view.project(button.position), view.project(link.points[button.stop]), amber,
                    width, button.inferred ? 2.f : 5.f);
            node(button.position, true);
        }
        for (size_t j = 0; j < link.points.size(); ++j)
            node(link.points[j], link.kind == "control" && !j);
        drawn += draw->VtxBuffer.Size != initial_vertices;
        if (detail || !focus)
            return;
        char text[80];
        float height = last.y - first.y;
        if (link.kind == "lift") {
            auto [low, high] = std::minmax_element(link.points.begin(), link.points.end(),
                                                   [](Point p, Point q) { return p.y < q.y; });
            std::snprintf(text, sizeof(text), "电梯 · %zu 站 · %.0fm", link.points.size(), high->y - low->y);
            // Keep the next off-screen stop in each direction readable without
            // zooming all the way out of a deep shaft.
            for (int dir : {-1, 1}) {
                float next = std::numeric_limits<float>::max();
                ScreenPoint at{};
                for (auto stop : link.points) {
                    auto xy = view.project(stop);
                    float delta = (stop.y - player.y) * dir;
                    if (delta < 1 || delta >= next || rect.contains(xy[0], xy[1]))
                        continue;
                    auto start = view.project(stop.y > player.y ? *low : *high);
                    if (!clip_guide(rect, start, xy))
                        continue;
                    next = delta;
                    at = xy;
                }
                if (next < std::numeric_limits<float>::max()) {
                    char hint[48];
                    std::snprintf(hint, sizeof(hint), "停靠 %+.0fm", dir * next);
                    label(at, hint, color);
                }
            }
            if (hovered) {
                for (auto &button : link.buttons) {
                    auto xy = view.project(button.position);
                    if (!rect.contains(xy[0], xy[1]))
                        continue;
                    char hint[64];
                    std::snprintf(hint, sizeof(hint), "呼梯 · 第 %zu 站%s", button.stop + 1,
                                  button.inferred ? "（推定）" : "");
                    label(xy, hint, amber);
                }
            }
        } else if (link.kind == "control")
            std::snprintf(text, sizeof(text), "开关 → 机关");
        else if (link.kind == "platform")
            std::snprintf(text, sizeof(text), "移动平台 · %.0fm", auto_camera::length(sub(last, first)));
        else if (link.kind == "bridge")
            std::snprintf(text, sizeof(text), "彩虹桥");
        else if (link.kind == "rope")
            std::snprintf(text, sizeof(text), "绳索 · %.1fm", std::abs(height));
        else
            std::snprintf(text, sizeof(text), "弹跳 %+.1fm", height);
        auto caption = std::string(text) + " · " + state_label(device_state);
        if (clip_guide(rect, a, b))
            label({(a[0] + b[0]) * .5f, (a[1] + b[1]) * .5f}, caption.c_str(), color);
    };
    // Main view always draws the complete scene. Only screen clipping
    // removes paths. Hover and proximity affect emphasis, never coverage.
    if (!detail)
        for (const auto &link : scene.connections)
            if (&link != highlight)
                render(link, false);
    if (highlight)
        render(*highlight, true);
    if (observations_current) {
        std::set<std::uint64_t> marked_controls;
        for (const auto &control : observations->controls) {
            if (!control.id || !marked_controls.insert(control.id).second)
                continue;
            Point point{control.position.x, control.position.y, control.position.z};
            if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z) ||
                (detail && std::abs(point.y - view.center.y) > view.height_band))
                continue;
            auto projected = view.project(point);
            // No clipping or clamping: an off-screen switch must never masquerade
            // as a different reachable interaction point on the viewport edge.
            if (!rect.contains(projected[0], projected[1]))
                continue;
            bool pending = route && std::any_of(route->segments.begin(), route->segments.end(),
                [&](const auto &s) { return s.action == navigation::Action::activate && s.control == control.id; });
            auto device_state = availability(control.target);
            auto color = device_state == mechanisms::Availability::open
                             ? IM_COL32(95,255,224,int(255*opacity))
                             : device_state == mechanisms::Availability::unknown
                                 ? IM_COL32(180,187,200,int(230*opacity))
                                 : IM_COL32(255,192,85,int(255*opacity));
            float radius = pending ? 7.f : 4.f;
            draw->AddCircleFilled({projected[0],projected[1]},radius+2,IM_COL32(7,18,25,210),12);
            draw->AddQuad({projected[0]-radius,projected[1]}, {projected[0],projected[1]-radius},
                          {projected[0]+radius,projected[1]}, {projected[0],projected[1]+radius},color,2);
            ++drawn;
            if (detail)
                continue;
            if (pending || auto_camera::length(sub(point,player)) < 20.f ||
                (highlight && highlight->source == control.target)) {
                auto caption = pending && device_state == mechanisms::Availability::closed
                                   ? std::string("先操作此开关")
                                   : std::string("开关 · ") + state_label(device_state);
                label(projected,caption.c_str(),color);
            }
        }
    }
    state().drawn_connections[detail ? 1 : 0] = drawn;
}
} // namespace endfield_map::presentation
