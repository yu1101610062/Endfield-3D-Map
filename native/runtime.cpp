#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <sddl.h>
#include "MinHook.h"
#include "il2cpp_reader.hpp"
#include "map_host.h"
#include "runtime_control.hpp"
#ifdef MAP_INPROCESS
#include "presentation/state.hpp"
#include "presentation/graphics.hpp"
#include "launch_cooldown.hpp"
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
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
#ifdef MAP_INPROCESS
std::atomic<endfield_map::cooldown::ExitStamp*> exit_stamp{nullptr};
#endif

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
    // Recursive updates, HUD maintenance and toggles must never stall the game.
    std::unique_lock lock(sampler_lock, std::try_to_lock);
    if (!lock.owns_lock() || !sampling.load(std::memory_order_relaxed)) return;
    const auto now = std::chrono::steady_clock::now();
    if (now < next_sample) return;
    next_sample = now + std::chrono::microseconds(33334);
    try {
#ifdef MAP_INPROCESS
        endfield_map::presentation::publish(reader.sample_state());
#else
        const auto packet = reader.sample();
        if (!MapHostPublish(packet.data(), static_cast<std::uint32_t>(packet.size()))) {
            sample_error = "Cannot publish the current game sample";
            return;
        }
#endif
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
    // disabling confined to our sampler and presentation lifetime.
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<const wchar_t*>(module), &pinned)) return 1;
    if (!create_control()) return 2;
    try {
#ifdef MAP_INPROCESS
        try {exit_stamp.store(new endfield_map::cooldown::ExitStamp(endfield_map::cooldown::path()),std::memory_order_release);}catch(const std::exception&){/* Preferences may be unwritable; sampling still works. */}
        if (!endfield_map::presentation::install_graphics()) {
            status(RuntimeState::Failed, "Native graphics bootstrap failed: " + endfield_map::presentation::state().last_error());
            return 6;
        }
        // The independent launcher resumes the primary game thread only after
        // both graphics API observers are installed, before Unity creates devices.
        const auto bootstrap_name=L"Local\\EndfieldMap.GraphicsBootstrap."+std::to_wstring(GetCurrentProcessId());
        HANDLE ready=CreateEventW(nullptr,TRUE,TRUE,bootstrap_name.c_str());
        if (!ready) {status(RuntimeState::Failed,"Cannot publish graphics bootstrap readiness");return 7;}
#endif
        if (!wait_for_vm()) return 3;
#ifdef MAP_INPROCESS
        CloseHandle(ready);
#endif
        if (!install_callback()) return 4;
        bool active = false;
        ULONGLONG retry_at = 0;
        for (;;) {
            const bool desired = InterlockedCompareExchange(&control->desired_enabled, 0, 0) != 0;
            if (desired && !active && GetTickCount64() >= retry_at) {
#ifdef MAP_INPROCESS
                if (endfield_map::presentation::start()) {
#else
                if (MapHostStart()) {
#endif
                    { std::lock_guard lock(sampler_lock); next_sample = {}; sample_error.clear(); }
                    active = true;
                    sampling.store(true, std::memory_order_release);
                } else {
                    retry_at = GetTickCount64() + 10000;
                    status(RuntimeState::Failed, "Cannot start bundled map HUD, Windows error " + std::to_string(GetLastError()));
                }
            }
            if (!desired) {
                sampling.store(false, std::memory_order_release);
                if (active) {
                    // Wait only on our worker, while a last in-flight read finishes.
                    std::lock_guard lock(sampler_lock);
#ifdef MAP_INPROCESS
                    endfield_map::presentation::stop();
#else
                    MapHostStop();
#endif
                    active = false;
                }
                retry_at = 0;
                status(RuntimeState::Disabled, "Map disabled");
            } else if (active) {
                // The callback skips this lock while restarting a failed HUD.
                std::lock_guard lock(sampler_lock);
#ifdef MAP_INPROCESS
                const bool healthy = endfield_map::presentation::maintain();
                const auto presentation_error=endfield_map::presentation::state().last_error();
                const auto& graphics=endfield_map::presentation::state();
                std::string native_status="Reading game position; ";
                native_status+=graphics.backend==1?"DX11":graphics.backend==2?"Vulkan":"awaiting graphics";
                native_status+="; drawn="+std::to_string(graphics.drawn_frames.load())+"; worker="+std::to_string(graphics.worker_pid.load());
                native_status+="; seen="+std::to_string(graphics.seen_frames.load())+"; busy="+std::to_string(graphics.busy_frames.load())+"; contention="+std::to_string(graphics.contended_frames.load())+"; hidden="+std::to_string(graphics.hidden_frames.load());
                if(auto scene=graphics.scene.load()) {
                    native_status+="; scene="+scene->metadata.value("scene_id",std::string())+"; markers="+std::to_string(scene->markers.size())+"; visible=";
                    for(unsigned i=0;i<3;++i){if(i)native_status+="/";native_status+=std::to_string(graphics.marker_glyphs[i].load());}
                }
                if(!presentation_error.empty())native_status=presentation_error;
#else
                const bool healthy = MapHostMaintain() != 0;
#endif
                status(healthy ? RuntimeState::Running : RuntimeState::Failed,
#ifdef MAP_INPROCESS
                       healthy ? (sample_error.empty() ? native_status : sample_error) : "Recovering native map");
#else
                       healthy ? (sample_error.empty() ? "Reading game position" : sample_error) : "Recovering map HUD");
#endif
            }
            Sleep(100);
        }
    } catch (const std::exception& error) {
        sampling.store(false, std::memory_order_release);
        { std::lock_guard lock(sampler_lock);
#ifdef MAP_INPROCESS
          endfield_map::presentation::stop();
#else
          MapHostStop();
#endif
        }
        status(RuntimeState::Failed, error.what());
    } catch (...) {
        sampling.store(false, std::memory_order_release);
        { std::lock_guard lock(sampler_lock);
#ifdef MAP_INPROCESS
          endfield_map::presentation::stop();
#else
          MapHostStop();
#endif
        }
        status(RuntimeState::Failed, "Unexpected runtime failure");
    }
    return 5;
}
} // namespace

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void*) {
#ifdef MAP_INPROCESS
    if(reason==DLL_PROCESS_DETACH)if(auto stamp=exit_stamp.load(std::memory_order_acquire))stamp->mark();
#endif
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        HANDLE thread = CreateThread(nullptr, 0, run, module, 0, nullptr);
        if (!thread) return FALSE;
        CloseHandle(thread);
    }
    return TRUE;
}
