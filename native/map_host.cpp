#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define MAP_HOST_BUILD
#include "map_host.h"
#include "hud_presentation.hpp"
#include "position_channel.hpp"
#include "protocol.hpp"
#include <limits>
#include <memory>
#include <mutex>

namespace {
constexpr std::string_view waiting =
    "v1/0/0/-/-/unavailable/0/awaiting-tail-tick/-/-/-/-/0/-/-/-/0/-/-/-/-/-/-/initialization";
constexpr std::string_view disabled =
    "v1/0/0/-/-/unavailable/0/disabled/-/-/-/-/0/-/-/-/0/-/-/-/-/-/-/lifecycle";

std::filesystem::path package_directory() {
    static const wchar_t module_anchor = 0;
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, &module_anchor, &module))
        throw std::runtime_error("Cannot identify the map module");
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) throw std::runtime_error("Cannot locate the map module");
    path.resize(length);
    return std::filesystem::path(path).parent_path();
}

std::uint64_t utc_millis() {
    FILETIME time{};
    GetSystemTimePreciseAsFileTime(&time);
    ULARGE_INTEGER ticks{};
    ticks.LowPart = time.dwLowDateTime;
    ticks.HighPart = time.dwHighDateTime;
    return (ticks.QuadPart - 116444736000000000ULL) / 10000;
}

struct Session {
    const DWORD pid = GetCurrentProcessId();
    const std::string id;
    probe::PositionChannel output;
    probe::HudPresentation hud;

    explicit Session(std::int64_t serial) :
        id(std::to_string(pid) + "-" + std::to_string(serial)),
        hud(package_directory(), id, probe::HudOwner::standalone) {}

    bool publish(std::string_view packet) {
        const probe::Sample parsed(packet);
        return output.publish(parsed.json(pid, utc_millis(), id));
    }
};

std::mutex state_lock;
std::int64_t previous_serial = 0;
// Lifetime is explicitly closed by the owner. Never wait on a child in the
// Windows loader lock. Process termination closes the job handle automatically.
Session* active = nullptr;

DWORD start() {
    std::lock_guard lock(state_lock);
    if (active) return ERROR_SUCCESS;
    LARGE_INTEGER counter{};
    if (!QueryPerformanceCounter(&counter) ||
        previous_serial == std::numeric_limits<std::int64_t>::max()) return ERROR_INVALID_TIME;
    const auto serial = std::max<std::int64_t>(counter.QuadPart, previous_serial + 1);
    auto session = std::make_unique<Session>(serial);
    if (!session->output.create()) return ERROR_OPEN_FAILED;
    if (!session->publish(waiting)) return ERROR_WRITE_FAULT;
    session->hud.update(true);
    if (!session->hud.last_error().empty()) return ERROR_APP_INIT_FAILURE;
    previous_serial = serial;
    active = session.release();
    return ERROR_SUCCESS;
}

DWORD publish(const char* packet, std::uint32_t size) {
    if (!packet || size == 0 || size > 470) return ERROR_INVALID_PARAMETER;
    std::lock_guard lock(state_lock);
    if (!active) return ERROR_NOT_READY;
    const std::string_view bytes(packet, size);
    if (bytes.find('\0') != bytes.npos) return ERROR_INVALID_DATA;
    if (!active->publish(bytes)) return ERROR_WRITE_FAULT;
#ifndef MAP_NATIVE_RUNTIME
    active->hud.update(true);
#endif
    return ERROR_SUCCESS;
}

template <typename Action>
int checked_call(Action action) noexcept {
    DWORD result;
    try { result = action(); }
    catch (const std::bad_alloc&) { result = ERROR_NOT_ENOUGH_MEMORY; }
    catch (const std::exception&) { result = ERROR_INVALID_DATA; }
    catch (...) { result = ERROR_GEN_FAILURE; }
    SetLastError(result);
    return result == ERROR_SUCCESS ? 1 : 0;
}
} // namespace

extern "C" int MapHostStart(void) {
    return checked_call(start);
}

extern "C" int MapHostPublish(const char* packet, uint32_t size) {
    return checked_call([&] { return publish(packet, size); });
}

extern "C" int MapHostMaintain(void) {
    return checked_call([]() -> DWORD {
        std::lock_guard lock(state_lock);
        if (!active) return ERROR_NOT_READY;
        active->hud.update(true);
        return active->hud.last_error().empty() ? ERROR_SUCCESS : ERROR_APP_INIT_FAILURE;
    });
}

extern "C" void MapHostStop(void) {
    checked_call([]() -> DWORD {
        std::lock_guard lock(state_lock);
        std::unique_ptr<Session> session(std::exchange(active, nullptr));
        if (session && !session->publish(disabled)) return ERROR_WRITE_FAULT;
        // Session destroys the HUD (including its job) before the position channel.
        return ERROR_SUCCESS;
    });
}
