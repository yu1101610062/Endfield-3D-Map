#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "sample_state.hpp"
#include <array>
#include <cstddef>
#include <algorithm>
#include <vector>

namespace endfield_map::ipc {
constexpr std::uint32_t magic = 0x324d4645, version = 7;
constexpr size_t roi_capacity = 480 * 430 * 4, bulk_capacity = 128u * 1024 * 1024;
enum class Kind : std::uint32_t { none, scene, plan, visual_tier, scene_preview };
struct Request {
    std::uint64_t serial = 0, generation = 0;
    Kind kind = Kind::none;
    std::int32_t tier = -1;
    char scene[64]{};
    SampleState sample{};
    std::uint64_t captured_ms = 0;
    std::uint32_t width = 0, height = 0, bytes = 0;
};
struct Response {
    std::uint64_t serial = 0, generation = 0, session = 0;
    Kind kind = Kind::none;
    std::int32_t tier = -1;
    std::uint32_t bytes = 0, crc = 0, success = 0;
    char error[256]{};
};
struct alignas(64) Shared {
    std::uint32_t signature = 0, protocol = 0, size = 0, owner_pid = 0;
    std::uint64_t session = 0;
    volatile LONG stop = 0, request_sequence = 0, response_pending = 0;
    Request request;
    std::array<std::uint8_t, roi_capacity> roi;
    Response response;
    std::array<std::uint8_t, bulk_capacity> bulk;
};
inline bool valid(const Shared &s) {
    return s.signature == magic && s.protocol == version && s.size == sizeof(Shared) && s.session != 0;
}
inline bool snapshot_request(Shared &s, Request &r, std::vector<std::uint8_t> *pixels = nullptr) {
    for (int attempt = 0; attempt < 4; ++attempt) {
        auto seq = InterlockedCompareExchange(&s.request_sequence, 0, 0);
        if (seq & 1)
            continue;
        MemoryBarrier();
        r = s.request;
        if (r.bytes > roi_capacity || r.width > 480 || r.height > 430 ||
            !std::memchr(r.scene, 0, sizeof(r.scene)))
            return false;
        if (pixels)
            pixels->assign(s.roi.begin(), s.roi.begin() + r.bytes);
        MemoryBarrier();
        if (seq == InterlockedCompareExchange(&s.request_sequence, 0, 0))
            return true;
    }
    return false;
}
} // namespace endfield_map::ipc
