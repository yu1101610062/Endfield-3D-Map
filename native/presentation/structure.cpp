#include "ui.hpp"
#include "structure.hpp"
#include <imgui_internal.h>
#include <cstdio>

namespace endfield_map::presentation {
namespace {
using Screen = std::array<float, 2>;
ImVec2 pixel(Screen p) {
    return {p[0], p[1]};
}
constexpr ImU32 dark = IM_COL32(8, 18, 26, 218);
constexpr ImU32 axes[] = {IM_COL32(255, 120, 108, 255), IM_COL32(149, 243, 126, 255),
                          IM_COL32(101, 182, 255, 255)};

void paint_floor(ImDrawList *draw, const View &view, const auto_camera::FloorPatch &patch, float opacity) {
    auto project = [&](Point p) { return pixel(view.project(p)); };
    // The active surface remains legible behind overhead geometry. Only put
    // antialiasing on its perimeter, never along the mesh's internal seams.
    auto flags = draw->Flags;
    draw->Flags &= ~ImDrawListFlags_AntiAliasedFill;
    auto fill = IM_COL32(32, 240, 210, int(185 * opacity));
    for (auto &tri : patch.fill)
        draw->AddTriangleFilled(project(tri[0]), project(tri[1]), project(tri[2]), fill);
    draw->Flags = flags;
    for (auto &edge : patch.outline) {
        auto a = project(edge[0]), b = project(edge[1]);
        draw->AddLine(a, b, IM_COL32(4, 37, 43, int(225 * opacity)), 3);
        draw->AddLine(a, b, IM_COL32(147, 255, 232, int(255 * opacity)), 1.5f);
    }
}

void guide_line(ImDrawList *draw, ImVec2 a, ImVec2 b, ImU32 color, bool solid, bool terminal) {
    float dx = b.x - a.x, dy = b.y - a.y, span = std::hypot(dx, dy);
    if (span < 1)
        return;
    auto along = [&](float s) { return ImVec2{a.x + dx * s / span, a.y + dy * s / span}; };
    if (solid) {
        draw->AddLine(a, b, dark, 4);
        draw->AddLine(a, b, color, 2);
        return;
    }
    // Limit work during manual pans far outside the map.
    float step = std::max(9.f, span / 100);
    for (float d = 0; d < span; d += step) {
        auto from = along(d), to = along(std::min(span, d + step * .60f));
        draw->AddLine(from, to, IM_COL32(7, 15, 23, 170), 2.5f);
        draw->AddLine(from, to, terminal ? color : (color & 0xffffff) | (155u << 24), 1.3f);
    }
}
void tag(ImDrawList *draw, std::vector<Rect> &labels, ImVec2 at, const char *text, ImU32 color) {
    auto size = ImGui::CalcTextSize(text);
    auto x = at.x - size.x * .5f, y = at.y - size.y * .5f;
    labels.push_back({x - 4, y - 3, size.x + 8, size.y + 6});
    draw->AddRectFilled({x - 3, y - 2}, {x + size.x + 3, y + size.y + 2}, dark, 3);
    draw->AddText({x, y}, color, text);
}
constexpr const char *names[] = {"X", "Y", "Z"};
constexpr Point unit[] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};

void compass(ImDrawList *draw, std::vector<Rect> &labels, const View &view, Point player, bool locked) {
    auto r = view.rect;
    if (r.h < 90 || r.w < 145)
        return;
    float bottom = r.y + r.h - (locked ? 6 : 24);
    bool large = r.w >= 320 && r.h >= 188;
    float h = large ? 75.f : 54.f;
    float w = large ? 160.f : 127.f;
    float radius = h * .5f - (large ? 7 : 0);
    ImVec2 o{r.x + 6 + h * .5f, bottom - h + radius};
    auto feet = view.project(player);
    if (Rect{r.x, bottom - h - 12, w + 18, h + 24}.contains(feet[0], feet[1]))
        return;
    labels.push_back({r.x + 6, bottom - h, w, h});
    draw->AddRectFilled({r.x + 6, bottom - h}, {r.x + 6 + w, bottom}, dark, 5);
    float values[] = {player.x, player.y, player.z};
    for (int i = 0; i < 3; ++i) {
        float dx = dot(view.basis.right, unit[i]), dy = -dot(view.basis.up, unit[i]);
        float length = std::hypot(dx, dy);
        if (length > .1f) {
            float scale = (radius - 13) / std::sqrt(length);
            ImVec2 tip{o.x + dx * scale, o.y + dy * scale};
            draw->AddLine(o, tip, axes[i], 2);
            float t = (radius - 8) / length;
            draw->AddText({o.x + dx * t - 4, o.y + dy * t - 7}, axes[i], names[i]);
        }
        char text[32];
        std::snprintf(text, sizeof(text), large ? "%s  %.1f" : "%s %.0f", names[i], values[i]);
        draw->AddText({r.x + h + 8, bottom - h + (i + .5f) * h / 3 - 7}, axes[i], text);
    }
    draw->AddCircleFilled(o, 2.5f, IM_COL32_WHITE);
    if (large)
        draw->AddText(ImGui::GetFont(), 11.f, {o.x - 14, bottom - 14}, IM_COL32(200, 210, 216, 230), "0,0,0");
}

void gradient(ImDrawList *draw, ImVec2 a, ImVec2 b, ImU32 start, ImU32 end) {
    if (std::hypot(b.x - a.x, b.y - a.y) < 1)
        return;
    draw->AddLine(a, b, dark, 5);
    int first = draw->VtxBuffer.Size;
    draw->AddLine(a, b, IM_COL32_WHITE, 3);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(draw, first, draw->VtxBuffer.Size, a, b, start, end);
}

void level_marks(ImDrawList *draw, std::vector<Rect> &labels, const View &view, Point player,
                 const auto_camera::FloorColumn &column, bool grounded) {
    if (std::hypot(column.origin.x - player.x, column.origin.z - player.z) > 1.5f)
        return;
    auto r = view.rect;
    auto feet = pixel(view.project(player));
    auto inset = auto_camera::inset_rect(r);
    float dx = view.basis.right.y, dy = -view.basis.up.y, norm = std::hypot(dx, dy);
    if (norm < .1f)
        return;
    dx /= norm;
    dy /= norm;
    // Connect actual intersections in height order. Keep the player's axis
    // visible in a shaft, but never put a floor tick in midair.
    auto &hits = column.crossings;
    if (!hits.empty() && std::abs(dx) < .01f) {
        float low = view.project({player.x, hits.front().y, player.z})[1];
        float high = view.project({player.x, hits.back().y, player.z})[1];
        float top = std::min({low, high, feet.y});
        labels.push_back({feet.x - 5, top - 4, 10, std::max({low, high, feet.y}) - top + 8});
    }
    auto split =
        std::lower_bound(hits.begin(), hits.end(), player.y, [](auto hit, float y) { return hit.y < y; });
    for (int sign : {-1, 1}) {
        ImVec2 from = feet;
        ImU32 previous = grounded ? IM_COL32(40, 250, 214, 255) : axes[1];
        bool labelled = false;
        auto it = split;
        while (sign > 0 ? it != hits.end() : it != hits.begin()) {
            auto hit = sign > 0 ? *it++ : *--it;
            float delta = hit.y - player.y;
            if (grounded && std::abs(delta) < 1.6f)
                continue;
            auto point = view.project({player.x, hit.y, player.z});
            auto at = pixel(point);
            auto color = hit.color | IM_COL32_A_MASK;
            gradient(draw, from, at, previous, color);
            from = at;
            previous = color;
            if (r.contains(at.x, at.y)) {
                draw->AddCircleFilled(at, 4.5f, dark);
                draw->AddCircleFilled(at, 3.3f, color);
                draw->AddCircle(at, 3.5f, IM_COL32(238, 246, 255, 220), 12, 1);
            }
            // Label just the closest floor on each side. Bring a cropped label
            // to the edge along the projected Y axis, including during manual rotation.
            if (labelled || std::abs(delta) < 1.6f || r.h < 90 || r.w < 165 || !r.contains(feet.x, feet.y))
                continue;
            labelled = true;
            Rect safe{r.x + 9, r.y + 16, r.w - 18, r.h - 36};
            auto start = view.project(player);
            if (!clip_guide(safe, start, point) || inset.contains(point[0], point[1]))
                continue;
            auto end = pixel(point);
            float x = end.x - sign * 46, y = end.y;
            if (std::abs(y - feet.y) < 23)
                y = feet.y + (y <= feet.y ? -23.f : 23.f);
            if (!r.contains(x - 32, y - 10) || !r.contains(x + 32, y + 10) || inset.contains(x + 32, y - 10))
                continue;
            if (!safe.contains(at.x, at.y)) {
                draw->AddTriangleFilled({end.x + 7 * dx * sign, end.y + 7 * dy * sign},
                                        {end.x - 5 * dy, end.y + 5 * dx}, {end.x + 5 * dy, end.y - 5 * dx},
                                        color);
            }
            draw->AddLine(end, {x, y}, color, 1.5f);
            char text[32];
            std::snprintf(text, sizeof(text), "%+.1f m", delta);
            tag(draw, labels, {x, y}, text, IM_COL32(235, 248, 251, 255));
        }
    }
}
} // namespace

void Ui::structure_guides(ImDrawList *draw, const View &view, Point player) {
    guide_labels.clear();
    if (floor_patch)
        paint_floor(draw, view, *floor_patch, opacity);
    auto rect = view.rect;
    auto box = project_axes(view, player);
    auto origin = pixel(box[0]), feet = pixel(box[7]);
    for (int mask = 6; mask >= 0; --mask) {
        for (int i = 0; i < 3; ++i) {
            int bit = 1 << i;
            if (mask & bit)
                continue;
            auto a = box[mask], b = box[mask | bit];
            if (!clip_guide(rect, a, b))
                continue;
            bool terminal = (mask | bit) == 7;
            guide_line(draw, pixel(a), pixel(b), axes[i], mask == 0, terminal);
            if (!terminal)
                continue;
            float span = std::hypot(b[0] - a[0], b[1] - a[1]);
            if (span < 50)
                continue;
            float t = std::max(.16f, 1 - 95 / span);
            ImVec2 pos{std::lerp(a[0], b[0], t), std::lerp(a[1], b[1], t)};
            if (i == 1)
                pos.x -= 14;
            if (std::hypot(pos.x - feet.x, pos.y - feet.y) > 23)
                tag(draw, guide_labels, pos, names[i], axes[i]);
        }
    }
    if (rect.contains(origin.x, origin.y)) {
        for (int i = 0; i < 3; ++i) {
            float dx = dot(view.basis.right, unit[i]), dy = -dot(view.basis.up, unit[i]);
            float n = std::hypot(dx, dy);
            if (n < .1f)
                continue;
            dx /= n;
            dy /= n;
            ImVec2 tip{origin.x + 35 * dx, origin.y + 35 * dy};
            guide_line(draw, origin, tip, axes[i], true, false);
            draw->AddTriangleFilled(tip, {tip.x - 7 * dx - 3 * dy, tip.y - 7 * dy + 3 * dx},
                                    {tip.x - 7 * dx + 3 * dy, tip.y - 7 * dy - 3 * dx}, axes[i]);
            tag(draw, guide_labels, {origin.x + 46 * dx, origin.y + 46 * dy}, names[i], axes[i]);
        }
        draw->AddCircleFilled(origin, 4, dark);
        draw->AddCircleFilled(origin, 2.5f, IM_COL32_WHITE);
        tag(draw, guide_labels, {origin.x, origin.y + (origin.y < feet.y ? -15.f : 15.f)}, "0,0,0",
            IM_COL32_WHITE);
    }
    if (floor_column)
        level_marks(draw, guide_labels, view, player, *floor_column, bool(floor_patch));
    compass(draw, guide_labels, view, player, locked);
}
} // namespace endfield_map::presentation
