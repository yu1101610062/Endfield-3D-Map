#include "ui.hpp"
#include <cstdio>
#include <cfloat>

namespace endfield_map::presentation {
namespace {
ImU32 color(std::string_view kind, float alpha) {
    const auto a = int(alpha * 255);
    if (kind == "rope")
        return IM_COL32(111, 204, 219, a);
    if (kind == "jump")
        return IM_COL32(128, 213, 164, a);
    if (kind == "lift")
        return IM_COL32(115, 176, 238, a);
    if (kind == "bridge")
        return IM_COL32(207, 178, 135, a);
    if (kind == "platform")
        return IM_COL32(132, 185, 219, a);
    if (kind == "portal" || kind == "teleport")
        return IM_COL32(196, 157, 235, a);
    if (kind == "door")
        return IM_COL32(197, 185, 151, a);
    if (kind == "switch")
        return IM_COL32(238, 177, 111, a);
    if (kind == "obstacle" || kind == "hazard")
        return IM_COL32(220, 140, 134, a);
    if (kind == "puzzle")
        return IM_COL32(190, 172, 225, a);
    if (kind == "exit")
        return IM_COL32(139, 216, 188, a);
    return IM_COL32(167, 190, 193, a);
}
void glyph(ImDrawList *d, ImVec2 p, std::string_view kind, ImU32 c, float alpha) {
    auto point = [&](float x, float y) { return ImVec2{p.x + x, p.y + y}; };
    auto line = [&](float x0, float y0, float x1, float y1) {
        // Integer widths use ImGui's baked AA-line texture instead of expanding
        // four geometry vertices per stroke edge on every frame.
        d->AddLine(point(x0, y0), point(x1, y1), c, 1.f);
    };
    d->AddCircleFilled(p, 7, IM_COL32(8, 14, 18, int(alpha * 220)), 12);
    if (kind == "portal" || kind == "teleport") {
        d->AddEllipse(p, {3.5f, 5.5f}, c, 0, 12, 1.f);
        d->AddEllipse(p, {1.3f, 2.5f}, c, 0, 8, 1.f);
    } else if (kind == "lift" || kind == "jump") {
        line(-4, 0, 0, -4);
        line(0, -4, 4, 0);
        line(0, -4, 0, 4);
        if (kind == "lift") {
            line(-4, 1, 0, 5);
            line(0, 5, 4, 1);
        } else
            line(-4, 5, 4, 5);
    } else if (kind == "rope") {
        line(-5, -3, 5, -3);
        line(5, -3, 0, 3);
        line(0, 3, -5, -3);
        line(0, 3, 0, 5);
    } else if (kind == "bridge" || kind == "platform") {
        line(-5, 2, 5, 2);
        if (kind == "bridge") {
            line(-4, 5, -4, -3);
            line(-4, -3, 4, -3);
            line(4, -3, 4, 5);
        } else {
            line(-4, -2, -2, -4);
            line(-2, -4, -4, -6);
            line(-4, -4, 4, -4);
        }
    } else if (kind == "door" || kind == "exit") {
        d->AddRect(point(-3, -5), point(3, 5), c, 0, 0, 1.f);
        line(0, 0, 5, 0);
        if (kind == "exit") {
            line(3, -2, 5, 0);
            line(5, 0, 3, 2);
        }
    } else if (kind == "switch") {
        d->AddRect(point(-4, 2), point(4, 5), c, 0, 0, 1.f);
        line(0, 2, 3, -4);
        d->AddCircle(point(3, -4), 2, c, 8, 1.f);
    } else if (kind == "obstacle" || kind == "hazard") {
        d->AddTriangle(point(0, -5), point(5, 4), point(-5, 4), c, 1.f);
        line(0, -2, 0, 0);
        d->AddCircleFilled(point(0, 2), .8f, c, 4);
    } else {
        d->AddQuad(point(0, -5), point(5, 0), point(0, 5), point(-5, 0), c, 1.f);
        if (kind == "puzzle") {
            line(-2, 0, 2, 0);
            line(0, -2, 0, 2);
        }
    }
}
bool overlaps(Rect a, Rect b) {
    return a.x < b.x + b.w && a.x + a.w > b.x && a.y < b.y + b.h && a.y + a.h > b.y;
}
} // namespace
void Ui::markers(ImDrawList *draw, const View &view, int mode, const SceneData &scene,
                 const SampleState &sample) {
    auto &layout = marker_layouts[mode];
    const Point player{sample.x, sample.y, sample.z};
    bool changed = layout.update(scene.markers, view, player, sample.tier_index, mode, scene.revision);
    state().marker_glyphs[mode] = unsigned(layout.entries.size());
    auto *font = ImGui::GetFont();
    const float text_size = 11.f;
    const auto mouse = ImGui::GetIO().MousePos;
    auto under_guide = [&](const auto &e) {
        Rect icon{e.xy[0] - 7, e.xy[1] - 12, e.count > 1 ? 32.f : 14.f, 19};
        return mode == 0 && std::any_of(guide_labels.begin(), guide_labels.end(),
                                        [&](Rect guide) { return overlaps(guide, icon); });
    };
    for (const auto &e : layout.entries) {
        if (under_guide(e))
            continue;
        const auto &m = scene.markers[e.index];
        const float alpha = opacity * (e.same_floor ? 1.f : .62f);
        const auto c = color(m.kind, alpha);
        const ImVec2 p{e.xy[0], e.xy[1]};
        glyph(draw, p, m.kind, c, alpha);
        if (e.count > 1) {
            char count[16];
            std::snprintf(count, sizeof(count), e.count > 99 ? "99+" : "%u", e.count);
            auto size = font->CalcTextSizeA(10, FLT_MAX, 0, count);
            draw->AddRectFilled({p.x + 5, p.y - 12}, {p.x + 8 + size.x, p.y - 1}, IM_COL32(8, 14, 18, 200));
            draw->AddText(font, 10, {p.x + 6, p.y - 12}, c, count);
        }
        // Tooltips share the parent draw list and therefore stay inside the
        // cropped overlay target; separate ImGui tooltip windows would be cut off.
        if (!locked && std::hypot(mouse.x - p.x, mouse.y - p.y) < 8) {
            char text[256];
            std::snprintf(text, sizeof(text), "%s · %.0fm · 高差 %+.0fm%s", m.label.c_str(),
                          std::sqrt(e.distance2), e.height_delta, e.count > 1 ? " · 重叠装置" : "");
            auto size = font->CalcTextSizeA(text_size, FLT_MAX, 0, text);
            ImVec2 at{std::clamp(p.x + 10, view.rect.x + 2,
                                 std::max(view.rect.x + 2, view.rect.x + view.rect.w - size.x - 6)),
                      std::clamp(p.y + 10, view.rect.y + 22,
                                 std::max(view.rect.y + 22, view.rect.y + view.rect.h - 36))};
            draw->AddRectFilled({at.x - 2, at.y - 1}, {at.x + size.x + 3, at.y + 15},
                                IM_COL32(8, 14, 18, 235));
            draw->AddText(font, text_size, at, color(m.kind, 1), text);
        }
    }
    // Four nearby labels, with collision avoidance. Glyphs stay fixed in screen
    // pixels; enlarging/zooming reveals more individual devices without blurring.
    auto &names = marker_names[mode];
    if (changed) {
        names.clear();
        const auto xy = view.project(player);
        std::array<Rect, 7> occupied{};
        unsigned used = 3, labels = 0;
        occupied[0] = {xy[0] - 15, xy[1] - 15, 30, 30};
        occupied[1] = {view.rect.x, view.rect.y, view.rect.w, 22};
        occupied[2] = {view.rect.x, view.rect.y + view.rect.h - 22, view.rect.w, 22};
        for (auto index : layout.nearest) {
            const auto &e = layout.entries[index];
            if (labels == 4 || e.distance2 > 90 * 90)
                break;
            if (under_guide(e))
                continue;
            const auto &m = scene.markers[e.index];
            char text[256], suffix[32]{};
            if (std::abs(e.height_delta) >= 4)
                std::snprintf(suffix, sizeof(suffix), " %s%.0fm", e.height_delta > 0 ? "↑" : "↓",
                              std::abs(e.height_delta));
            if (e.count > 1)
                std::snprintf(text, sizeof(text), "%s +%u%s", m.label.c_str(), e.count - 1, suffix);
            else
                std::snprintf(text, sizeof(text), "%s%s", m.label.c_str(), suffix);
            const float width = font->CalcTextSizeA(text_size, FLT_MAX, 0, text).x + 5;
            for (auto at : {ImVec2{e.xy[0] + 10, e.xy[1] - 7}, ImVec2{e.xy[0] - width - 10, e.xy[1] - 7},
                            ImVec2{e.xy[0] + 10, e.xy[1] + 10}}) {
                Rect box{at.x, at.y, width, 15};
                if (box.x < view.rect.x + 2 || box.y < view.rect.y + 2 ||
                    box.x + box.w > view.rect.x + view.rect.w - 2 ||
                    box.y + box.h > view.rect.y + view.rect.h - 2)
                    continue;
                bool blocked = false;
                if (mode == 0)
                    for (auto guide : guide_labels)
                        blocked |= overlaps(box, guide);
                for (unsigned i = 0; i < used; ++i)
                    if (overlaps(box, occupied[i])) {
                        blocked = true;
                        break;
                    }
                if (blocked)
                    continue;
                names.push_back({box, text, index});
                occupied[used++] = box;
                ++labels;
                break;
            }
        }
    }
    for (const auto &name : names) {
        if (mode == 0 && std::any_of(guide_labels.begin(), guide_labels.end(),
                                     [&](Rect guide) { return overlaps(guide, name.rect); }))
            continue;
        const auto &e = layout.entries[name.entry];
        if (under_guide(e))
            continue;
        const auto &m = scene.markers[e.index];
        auto r = name.rect;
        draw->AddRectFilled({r.x, r.y}, {r.x + r.w, r.y + r.h}, IM_COL32(8, 14, 18, int(opacity * 185)));
        draw->AddText(font, text_size, {r.x + 2, r.y}, color(m.kind, opacity * (e.same_floor ? 1.f : .8f)),
                      name.text.c_str());
    }
    state().marker_labels[mode] = unsigned(names.size());
}
} // namespace endfield_map::presentation
