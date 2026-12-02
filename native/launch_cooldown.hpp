#pragma once
#include "win32_raii.hpp"
#include <algorithm>
#include <cstdint>

namespace endfield_map::cooldown {
constexpr LONG signature = 0x32434645;
struct Record {
    LONG magic = 0, version = 1;
    alignas(8) volatile LONG64 exited = 0;
};
inline std::uint64_t now() {
    FILETIME t{};
    GetSystemTimeAsFileTime(&t);
    return (std::uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime;
}
inline std::filesystem::path path() {
    wchar_t directory[32768]{};
    auto count = GetEnvironmentVariableW(L"LOCALAPPDATA", directory, 32768);
    win32::check(count && count < 32768, "Locate launcher preferences");
    return std::filesystem::path(directory) / L"Endfield3DMap" / L"last-normal-exit.bin";
}
inline DWORD remaining_ms(const std::filesystem::path &file, DWORD grace = 45000) {
    win32::Handle handle(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!handle.h)
        return 0;
    Record record;
    DWORD bytes = 0;
    if (!ReadFile(handle.h, &record, sizeof(record), &bytes, nullptr) || bytes != sizeof(record) ||
        record.magic != signature || record.version != 1)
        return 0;
    auto time = now(), exit = std::uint64_t(record.exited);
    if (!exit || exit > time)
        return 0;
    auto elapsed = (time - exit) / 10000;
    return elapsed >= grace ? 0 : DWORD(grace - elapsed);
}
// A file-backed record owned by this tool. Process detach touches mapped bytes
// only; it neither opens files nor waits under the Windows loader lock.
struct ExitStamp {
    win32::Handle file, mapping;
    win32::Mapping view;
    Record *record = nullptr;
    explicit ExitStamp(const std::filesystem::path &location) {
        std::filesystem::create_directories(location.parent_path());
        file = win32::Handle(CreateFileW(location.c_str(), GENERIC_READ | GENERIC_WRITE,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                                         FILE_ATTRIBUTE_NORMAL, nullptr));
        win32::check(file.h != nullptr, "Open launcher session stamp");
        mapping =
            win32::Handle(CreateFileMappingW(file.h, nullptr, PAGE_READWRITE, 0, sizeof(Record), nullptr));
        win32::check(mapping.h != nullptr, "Map launcher session stamp");
        view.p = MapViewOfFile(mapping.h, FILE_MAP_WRITE, 0, 0, sizeof(Record));
        win32::check(view.p != nullptr, "Access launcher session stamp");
        record = static_cast<Record *>(view.p);
        record->version = 1;
        InterlockedExchange(&record->magic, signature);
    }
    void mark() noexcept {
        InterlockedExchange64(&record->exited, LONG64(now()));
    }
};
} // namespace endfield_map::cooldown
