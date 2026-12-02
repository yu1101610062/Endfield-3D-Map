#pragma once
#include "view.hpp"
#include <span>
#include <string>
#include <vector>

namespace endfield_map::presentation {
struct Marker {
    assets::Point position;
    int tier_index = -1;
    std::string kind, label;
};
struct MarkerEntry {
    size_t index = 0;
    std::array<float, 2> xy{};
    unsigned count = 0;
    bool same_floor = false;
    float distance2 = 0, height_delta = 0;
};
// Reused screen cells bound glyph work even in scenes with thousands of entities.
// Other floors remain visible, dimmed, because they often hold the route upstairs.
struct MarkerLayout {
    std::vector<MarkerEntry> cells, entries;
    std::vector<size_t> nearest;
    std::array<float, 17> previous{};
    const Marker *source = nullptr;
    size_t source_size = 0;
    std::uint64_t source_revision = 0;
    int previous_tier = -1, previous_mode = -1;
    bool update(std::span<const Marker> markers, const View &view, Point player, int tier, int mode,
                std::uint64_t revision = 0) {
        std::array key{view.rect.x,
                       view.rect.y,
                       view.rect.w,
                       view.rect.h,
                       view.basis.right.x,
                       view.basis.right.y,
                       view.basis.right.z,
                       view.basis.up.x,
                       view.basis.up.y,
                       view.basis.up.z,
                       view.center.x,
                       view.center.y,
                       view.center.z,
                       view.scale,
                       player.x,
                       player.y,
                       player.z};
        if (revision && source_revision == revision && source == markers.data() &&
            source_size == markers.size() && previous_tier == tier && previous_mode == mode &&
            previous == key)
            return false;
        previous = key;
        source = markers.data();
        source_size = markers.size();
        source_revision = revision;
        previous_tier = tier;
        previous_mode = mode;
        entries.clear();
        nearest.clear();
        if (view.rect.w <= 0 || view.rect.h <= 0)
            return true;
        const auto &r = view.rect;
        const float cell = std::max(18.f, std::ceil(std::sqrt(r.w * r.h / 650.f)));
        const auto columns = size_t(std::ceil(r.w / cell)), rows = size_t(std::ceil(r.h / cell));
        cells.assign(columns * rows, {});
        for (size_t i = 0; i < markers.size(); ++i) {
            const auto &m = markers[i];
            if (mode == 2 && std::abs(m.position.z - view.center.z) > 80)
                continue;
            auto xy = view.project(m.position);
            if (!std::isfinite(xy[0]) || !std::isfinite(xy[1]) || xy[0] < r.x + 8 || xy[0] >= r.x + r.w - 8 ||
                xy[1] < r.y + 22 || xy[1] >= r.y + r.h - 22)
                continue;
            auto delta = sub(m.position, player);
            bool same = tier >= 0 && m.tier_index >= 0 ? tier == m.tier_index : std::abs(delta.y) <= 6;
            auto &slot = cells[size_t((xy[1] - r.y) / cell) * columns + size_t((xy[0] - r.x) / cell)];
            auto count = slot.count + 1;
            const float distance = dot(delta, delta);
            if (!slot.count || (same && !slot.same_floor) ||
                (same == slot.same_floor &&
                 (std::abs(delta.y) < std::abs(slot.height_delta) ||
                  (std::abs(delta.y) == std::abs(slot.height_delta) && distance < slot.distance2))))
                slot = {i, xy, count, same, distance, delta.y};
            slot.count = count;
        }
        for (const auto &slot : cells)
            if (slot.count)
                entries.push_back(slot);
        nearest.resize(entries.size());
        for (size_t i = 0; i < nearest.size(); ++i)
            nearest[i] = i;
        std::sort(nearest.begin(), nearest.end(),
                  [&](size_t a, size_t b) { return entries[a].distance2 < entries[b].distance2; });
        return true;
    }
};
} // namespace endfield_map::presentation
