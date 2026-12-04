#pragma once
#include <cstdint>
#include <cstring>
#include <cmath>
namespace endfield_map {
enum class TrackingStatus : std::uint8_t { unavailable, none, pending, tracked };
struct TrackingTarget {
    TrackingStatus status = TrackingStatus::unavailable;
    std::uint8_t custom = 0;
    std::int32_t tier = -1, tier_index = -1;
    float x = 0, y = 0, z = 0;
    char key[256]{}, scene[64]{}, map[64]{}, label[128]{};
    char error[128]{}; // diagnostic only, never shown as product instructions
    bool unresolved_height() const {
        return custom && std::abs(y) < .001f;
    }
};
inline bool valid_target(const TrackingTarget &t) {
    return t.status <= TrackingStatus::tracked && t.custom <= 1 && std::isfinite(t.x) && std::isfinite(t.y) &&
           std::isfinite(t.z) && std::memchr(t.key, 0, sizeof(t.key)) &&
           std::memchr(t.scene, 0, sizeof(t.scene)) && std::memchr(t.map, 0, sizeof(t.map)) &&
           std::memchr(t.label, 0, sizeof(t.label)) && std::memchr(t.error, 0, sizeof(t.error)) &&
           (t.status != TrackingStatus::tracked || (t.key[0] && t.scene[0]));
}
inline bool same_target(const TrackingTarget &a, const TrackingTarget &b) {
    return a.status == b.status && a.custom == b.custom && a.tier == b.tier && a.tier_index == b.tier_index &&
           a.x == b.x && a.y == b.y && a.z == b.z && !std::strcmp(a.key, b.key) &&
           !std::strcmp(a.scene, b.scene);
}
} // namespace endfield_map
