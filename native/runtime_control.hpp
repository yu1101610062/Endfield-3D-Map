#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>
#include <string>

namespace endfield_map {
inline constexpr DWORD control_magic = 0x50414d45; // EMAP
inline constexpr DWORD control_version = 1;
enum class RuntimeState : LONG { Starting = 1, Ready = 2, Running = 3, Disabled = 4, Failed = 5 };

struct Control {
    DWORD magic;
    DWORD size;
    DWORD version;
    DWORD pid;
    volatile LONG desired_enabled;
    volatile LONG state;
    // Status writer uses an odd/even sequence. The command is independent.
    volatile LONG sequence;
    DWORD reserved;
    std::uint64_t samples;
    std::uint64_t heartbeat_ms;
    char message[256];
};
static_assert(sizeof(Control) == 304);

inline std::wstring control_name(DWORD pid) {
    return L"Local\\EndfieldMap.Control.v1." + std::to_wstring(pid);
}
inline bool valid_control(const Control& value, DWORD pid) {
    return value.magic == control_magic && value.size == sizeof(Control) &&
        value.version == control_version && value.pid == pid;
}
} // namespace endfield_map
