#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <sddl.h>
#include "MinHook.h"
#include "il2cpp_reader.hpp"
#include "runtime_control.hpp"
#include "display_protocol.hpp"
#include "map_child.hpp"
#include "launch_cooldown.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <exception>
#include <mutex>
#include <string>

namespace {
using endfield_map::Control;
using endfield_map::RuntimeState;
endfield_map::Reader reader;
Control* control = nullptr;
HANDLE control_mapping = nullptr;
std::atomic<bool> sampling{false};
std::atomic<std::uint64_t> sample_count{0};
std::mutex sampler_lock;

using ExecuteTasks = void (*)(const void* method);
ExecuteTasks original_execute = nullptr;
using RuntimeInvoke = void* (*)(const void*, void*, void**, void**);
RuntimeInvoke original_invoke = nullptr;
using ThreadCurrent = void* (*)();
ThreadCurrent managed_thread_current = nullptr;
HMODULE game_assembly = nullptr;
std::atomic<bool> vm_ready{false};
std::atomic_flag connecting = ATOMIC_FLAG_INIT;
std::atomic<ULONGLONG> connect_after{0};
void* hook_address = nullptr;
std::chrono::steady_clock::time_point next_sample;
std::string sample_error;
std::atomic<endfield_map::cooldown::ExitStamp*> exit_stamp{nullptr};

using Display = endfield_map::win32::Child<endfield_map::display::Shared>;
using endfield_map::display::Batch;
using endfield_map::display::Queries;
// Only access the following fields under sampler_lock. No scene geometry,
// serialization or window ownership is needed in the game process.
endfield_map::display::Shared *channel = nullptr;
Queries queries;
std::optional<Batch> pending;
size_t device_cursor = 0, inspection_cursor = 0, variable_cursor = 0, resource_cursor = 0, navigation_cursor = 0;
ULONGLONG next_devices = 0;

void sample_mechanisms(const endfield_map::SampleState &sample) {
    const auto now = GetTickCount64();
    if (!sample.valid || !queries.revision || queries.generation != sample.generation ||
        queries.scene != sample.scene || now < next_devices || pending ||
        (queries.devices.empty() && queries.inspection.empty() && queries.variables.empty() && queries.resources.empty() &&
         queries.navigation.empty() &&
         !queries.player))
        return;
    next_devices = now + 50;
    Batch batch;
    batch.revision = queries.revision;
    batch.first = device_cursor;
    batch.inspection_first = inspection_cursor;
    batch.variable_first = variable_cursor;
    batch.resource_first = resource_cursor;
    batch.navigation_first = navigation_cursor;
    auto read = [&](auto &requests, size_t &cursor, auto &rows, size_t limit) {
        if (requests.empty())
            return;
        rows = reader.read_mechanisms(std::span(requests).subspan(cursor), limit);
        if (rows.empty()) {
            auto &row = rows.emplace_back();
            row.id = requests[cursor].id;
            row.sampled_ms = now;
        }
        cursor = (cursor + rows.size()) % requests.size();
    };
    read(queries.devices, device_cursor, batch.devices, 8);
    read(queries.inspection, inspection_cursor, batch.inspection, 4);
    if (!queries.variables.empty()) {
        batch.variables = reader.read_map_vars(std::span(queries.variables).subspan(variable_cursor), 8);
        if (batch.variables.empty()) {
            auto &row = batch.variables.emplace_back();
            row.request = queries.variables[variable_cursor];
            row.sampled_ms = now;
        }
        variable_cursor = (variable_cursor + batch.variables.size()) % queries.variables.size();
    }
    if (!queries.resources.empty()) {
        batch.resources = reader.read_resources(std::span(queries.resources).subspan(resource_cursor), 8);
        if (batch.resources.empty()) {
            auto &row = batch.resources.emplace_back();
            row.request = queries.resources[resource_cursor];
            row.sampled_ms = now;
        }
        resource_cursor = (resource_cursor + batch.resources.size()) % queries.resources.size();
    }
    if (!queries.navigation.empty()) {
        batch.navigation = reader.read_navigation_chunks(std::span(queries.navigation).subspan(navigation_cursor), 16);
        if (batch.navigation.empty()) {
            auto &row = batch.navigation.emplace_back();
            row.request = queries.navigation[navigation_cursor];
            row.sampled_ms = now;
            row.error = "navigation-read-empty";
        }
        navigation_cursor = (navigation_cursor + batch.navigation.size()) % queries.navigation.size();
    }
    if (queries.player &&
        ((!device_cursor && !queries.devices.empty()) ||
         (!inspection_cursor && !queries.inspection.empty()) ||
         (!variable_cursor && !queries.variables.empty()) ||
         (!resource_cursor && !queries.resources.empty()) ||
         (!navigation_cursor && !queries.navigation.empty()) ||
         (queries.devices.empty() && queries.inspection.empty() && queries.variables.empty() && queries.resources.empty() &&
          queries.navigation.empty())))
        batch.player = reader.read_player_interaction_origin();
    pending.emplace(std::move(batch));
}

void disconnect_display() {
    sampling.store(false, std::memory_order_release);
    std::lock_guard lock(sampler_lock);
    channel = nullptr;
    queries = {};
    pending.reset();
}

void status(RuntimeState state, const std::string& message) {
    InterlockedIncrement(&control->sequence);
    control->state = static_cast<LONG>(state);
    control->samples = sample_count.load();
    control->heartbeat_ms = GetTickCount64();
    const size_t length = (std::min)(message.size(), sizeof(control->message) - 1);
    std::memset(control->message, 0, sizeof(control->message));
    std::memcpy(control->message, message.data(), length);
    InterlockedIncrement(&control->sequence);
}

bool create_control() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    DWORD size = 0;
    const BOOL read = GetTokenInformation(token, TokenUser, user, sizeof(user), &size);
    CloseHandle(token);
    if (!read) return false;
    wchar_t* sid = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user)->User.Sid, &sid)) return false;
    const std::wstring sddl = L"D:(A;;GA;;;SY)(A;;GA;;;" + std::wstring(sid) + L")S:(ML;;NW;;;ME)";
    LocalFree(sid);
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                              &descriptor, nullptr)) return false;
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
    control_mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE, 0,
                                         sizeof(Control), endfield_map::control_name(GetCurrentProcessId()).c_str());
    const DWORD error = GetLastError();
    LocalFree(descriptor);
    if (!control_mapping) return false;
    if (error == ERROR_ALREADY_EXISTS) {
        CloseHandle(control_mapping);
        control_mapping = nullptr;
        return false;
    }
    control = static_cast<Control*>(MapViewOfFile(control_mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Control)));
    if (!control) { CloseHandle(control_mapping); control_mapping = nullptr; return false; }
    control->size = sizeof(Control);
    control->version = endfield_map::control_version;
    control->pid = GetCurrentProcessId();
    control->desired_enabled = 1;
    status(RuntimeState::Starting, "Waiting for the game's IL2CPP runtime");
    MemoryBarrier();
    control->magic = endfield_map::control_magic;
    return true;
}

void on_execute_tasks(const void* method) {
    original_execute(method);
    if (!sampling.load(std::memory_order_acquire)) return;
    // Recursive updates and toggles must never stall the game.
    std::unique_lock lock(sampler_lock, std::try_to_lock);
    if (!lock.owns_lock() || !sampling.load(std::memory_order_relaxed)) return;
    const auto now = std::chrono::steady_clock::now();
    if (now < next_sample) return;
    next_sample = now + std::chrono::microseconds(33334);
    try {
        auto sample = reader.sample_state();
        if (endfield_map::valid_sample(sample)) channel->publish(sample);
        sample_mechanisms(sample);
        sample_count.fetch_add(1, std::memory_order_relaxed);
        sample_error = reader.last_error();
    } catch (const std::exception& error) {
        sample_error = error.what();
    } catch (...) {
        sample_error = "Unexpected sampler failure";
    }
}

void* on_runtime_invoke(const void* method, void* object, void** arguments, void** exception) {
    void* result = original_invoke(method, object, arguments, exception);
    // Reuse the game's already attached thread. A non-null domain on a newly
    // created native thread does not prove that GC registration is ready.
    if (vm_ready.load(std::memory_order_acquire) || GetTickCount64() < connect_after.load() ||
        !managed_thread_current() || connecting.test_and_set(std::memory_order_acquire)) return result;
    try {
        if (!vm_ready.load(std::memory_order_acquire)) {
            if (reader.connect(game_assembly)) vm_ready.store(true, std::memory_order_release);
            else connect_after.store(GetTickCount64() + 250);
        }
    } catch (...) { connect_after.store(GetTickCount64() + 1000); }
    connecting.clear(std::memory_order_release);
    return result;
}

bool wait_for_vm() {
    const ULONGLONG deadline = GetTickCount64() + 180000;
    while (!(game_assembly = GetModuleHandleW(L"GameAssembly.dll"))) {
        if (GetTickCount64() >= deadline) {
            status(RuntimeState::Failed, "GameAssembly.dll did not load");
            return false;
        }
        Sleep(100);
    }
    const auto invoke = GetProcAddress(game_assembly, "il2cpp_runtime_invoke");
    managed_thread_current = reinterpret_cast<ThreadCurrent>(GetProcAddress(game_assembly, "il2cpp_thread_current"));
    if (!invoke || !managed_thread_current) {
        status(RuntimeState::Failed, "Game runtime is missing its invocation or thread exports");
        return false;
    }
    auto result = MH_Initialize();
    if (result == MH_ERROR_ALREADY_INITIALIZED) result = MH_OK;
    if (result == MH_OK) result = MH_CreateHook(reinterpret_cast<void*>(invoke),
        reinterpret_cast<void*>(&on_runtime_invoke), reinterpret_cast<void**>(&original_invoke));
    if (result == MH_OK) result = MH_EnableHook(reinterpret_cast<void*>(invoke));
    if (result != MH_OK) {
        status(RuntimeState::Failed, std::string("Cannot observe runtime initialization: ") + MH_StatusToString(result));
        return false;
    }
    while (!vm_ready.load(std::memory_order_acquire)) {
        if (GetTickCount64() >= deadline) {
            status(RuntimeState::Failed, "Game managed runtime initialization timed out");
            return false;
        }
        const auto error = reader.last_error();
        status(RuntimeState::Starting, error.empty() ? "Waiting for the game to initialize managed execution" : error);
        Sleep(100);
    }
    return true;
}

bool install_callback() {
    hook_address = reader.frame_callback();
    if (!hook_address) return false;
    auto result = MH_CreateHook(hook_address, reinterpret_cast<void*>(&on_execute_tasks),
                           reinterpret_cast<void**>(&original_execute));
    if (result == MH_OK) result = MH_EnableHook(hook_address);
    if (result != MH_OK) {
        status(RuntimeState::Failed, std::string("Cannot register frame callback: ") + MH_StatusToString(result));
        return false;
    }
    return true;
}

DWORD WINAPI run(void* module) {
    // Hook callbacks can be entered until process exit. Pin their code and keep
    // disabling confined to our sampler and external process lifetime.
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<const wchar_t*>(module), &pinned)) return 1;
    if (!create_control()) return 2;
    std::unique_ptr<Display> display;
    try {
        try {
            exit_stamp.store(new endfield_map::cooldown::ExitStamp(endfield_map::cooldown::path()),
                             std::memory_order_release);
        } catch (const std::exception &) { /* Preferences may be unwritable; sampling still works. */
        }
        if (!wait_for_vm())
            return 3;
        if (!install_callback())
            return 4;
        ULONGLONG retry_at = 0, next_status = 0;
        for (;;) {
            const bool desired = InterlockedCompareExchange(&control->desired_enabled, 0, 0) != 0;
            if (!desired || (display && WaitForSingleObject(display->process.h, 0) != WAIT_TIMEOUT)) {
                if (display) {
                    disconnect_display();
                    display.reset();
                    retry_at = desired ? GetTickCount64() + 3000 : 0;
                }
                status(desired ? RuntimeState::Failed : RuntimeState::Disabled,
                       desired ? "External map exited, retrying" : "Map disabled");
            }
            if (desired && !display && GetTickCount64() >= retry_at) {
                try {
                    display = std::make_unique<Display>(L"--display", GetCurrentProcessId(),
                                                        endfield_map::display::magic,
                                                        endfield_map::display::version, false);
                    std::lock_guard lock(sampler_lock);
                    next_sample = {};
                    sample_error.clear();
                    channel = display->shared;
                    sampling.store(true, std::memory_order_release);
                } catch (const std::exception &e) {
                    retry_at = GetTickCount64() + 5000;
                    status(RuntimeState::Failed, e.what());
                }
            }
            if (display) {
                auto &link = *display->shared;
                try {
                    if (auto request = link.requests.receive(); !request.is_null()) {
                        auto next = request.get<Queries>();
                        std::lock_guard lock(sampler_lock);
                        std::swap(queries, next);
                        device_cursor = inspection_cursor = variable_cursor = resource_cursor = navigation_cursor = next_devices = 0;
                        pending.reset();
                    }
                    std::optional<Batch> batch;
                    if (!link.observations.busy()) {
                        std::lock_guard lock(sampler_lock);
                        pending.swap(batch);
                    }
                    if (batch)
                        link.observations.send(batch->encode());
                    if (GetTickCount64() >= next_status) {
                        next_status = GetTickCount64() + 250;
                        std::string message;
                        {
                            std::lock_guard lock(sampler_lock);
                            message = sample_error;
                        }
                        if (message.empty())
                            message = "External CPU map PID " + std::to_string(display->pid) + "; drawn=" +
                                      std::to_string(InterlockedCompareExchange(&link.frames, 0, 0));
                        status(InterlockedCompareExchange(&link.ready, 0, 0) ? RuntimeState::Running
                                                                             : RuntimeState::Starting,
                               message);
                    }
                } catch (const std::exception &e) {
                    status(RuntimeState::Failed, e.what());
                }
            }
            Sleep(display ? 30 : 150);
        }
    } catch (const std::exception &error) {
        disconnect_display();
        status(RuntimeState::Failed, error.what());
    } catch (...) {
        disconnect_display();
        status(RuntimeState::Failed, "Unexpected runtime failure");
    }
    return 5;
}
} // namespace

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void*) {
    if(reason==DLL_PROCESS_DETACH)if(auto stamp=exit_stamp.load(std::memory_order_acquire))stamp->mark();
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        HANDLE thread = CreateThread(nullptr, 0, run, module, 0, nullptr);
        if (!thread) return FALSE;
        CloseHandle(thread);
    }
    return TRUE;
}
