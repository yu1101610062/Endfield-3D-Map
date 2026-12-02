#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include "runtime_control.hpp"
#include "game_discovery.hpp"
#include "official_launch.hpp"
#include "launcher_graphics.hpp"
#ifdef MAP_INPROCESS_LAUNCHER
#include "remote_loader.hpp"
#include "launch_cooldown.hpp"
#include "assets/worker.hpp"
#endif
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace {
struct Handle {
    HANDLE value = nullptr;
    explicit Handle(HANDLE handle = nullptr) : value(handle) {}
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

std::wstring wide(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}

std::runtime_error windows_error(const char* operation, DWORD error = GetLastError()) {
    return std::runtime_error(std::string(operation) + " failed (Windows error " + std::to_string(error) + ")");
}

void output(const std::string& text, bool error = false) {
    const DWORD id = error ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE;
    HANDLE target = GetStdHandle(id);
    if (!target || target == INVALID_HANDLE_VALUE) {
        AttachConsole(ATTACH_PARENT_PROCESS);
        target = GetStdHandle(id);
    }
    if (target && target != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        const std::string line = text + "\r\n";
        WriteFile(target, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    }
}

std::wstring quote(const std::wstring& value) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (const wchar_t ch : value) {
        if (ch == L'\\') { ++slashes; continue; }
        result.append(ch == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        result += ch;
        slashes = 0;
    }
    result.append(slashes * 2, L'\\');
    return result + L'"';
}

fs::path executable_path() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length == path.size()) throw windows_error("GetModuleFileNameW");
    path.resize(length);
    return fs::path(path);
}

fs::path executable_directory() {
    return executable_path().parent_path();
}

bool is_elevated() {
    HANDLE raw_token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw_token))
        throw windows_error("Read launcher token");
    Handle token(raw_token);
    TOKEN_ELEVATION elevation{};
    DWORD returned = 0;
    if (!GetTokenInformation(token.value, TokenElevation, &elevation, sizeof(elevation), &returned))
        throw windows_error("Read launcher elevation");
    return elevation.TokenIsElevated != 0;
}

void open_elevated_window() {
    const fs::path executable = executable_path();
    const std::wstring directory = executable.parent_path().wstring();
    SHELLEXECUTEINFOW launch{};
    launch.cbSize = sizeof(launch);
    launch.lpVerb = L"runas";
    launch.lpFile = executable.c_str();
    launch.lpDirectory = directory.c_str();
    launch.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&launch)) {
        const DWORD error = GetLastError();
        if (error != ERROR_CANCELLED) throw windows_error("Open administrator map controller", error);
    }
}

HMODULE remote_module(DWORD pid, const std::wstring& module_name) {
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid));
    if (snapshot.value == INVALID_HANDLE_VALUE) return nullptr;
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Module32FirstW(snapshot.value, &entry)) return nullptr;
    do {
        if (_wcsicmp(entry.szModule, module_name.c_str()) == 0) return entry.hModule;
    } while (Module32NextW(snapshot.value, &entry));
    return nullptr;
}

void load_runtime(HANDLE process, DWORD pid, const fs::path& library) {
    USHORT machine = 0, native_machine = 0;
    if (!IsWow64Process2(process, &machine, &native_machine)) throw windows_error("IsWow64Process2");
    if (machine != IMAGE_FILE_MACHINE_UNKNOWN || native_machine != IMAGE_FILE_MACHINE_AMD64)
        throw std::runtime_error("Endfield must be a Windows x64 process.");

    const auto load_library = GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");
    HMODULE local_module = nullptr;
    if (!load_library || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(load_library), &local_module))
        throw windows_error("Resolve LoadLibraryW");
    wchar_t module_path[32768]{};
    if (!GetModuleFileNameW(local_module, module_path, 32768)) throw windows_error("Resolve loader module");
    const std::wstring module_name = fs::path(module_path).filename().wstring();
    HMODULE target_module = nullptr;
    const ULONGLONG deadline = GetTickCount64() + 10000;
    while (!target_module && GetTickCount64() < deadline) {
        target_module = remote_module(pid, module_name);
        if (target_module) break;
        if (WaitForSingleObject(process, 25) == WAIT_OBJECT_0)
            throw std::runtime_error("The game exited before its Windows loader was ready.");
    }
    if (!target_module) throw std::runtime_error("Could not inspect the game's Windows loader module.");
    const auto offset = reinterpret_cast<const char*>(load_library) - reinterpret_cast<const char*>(local_module);
    const auto entry = reinterpret_cast<LPTHREAD_START_ROUTINE>(reinterpret_cast<char*>(target_module) + offset);
    const std::wstring path = library.wstring();
    const SIZE_T bytes = (path.size() + 1) * sizeof(wchar_t);
    void* memory = VirtualAllocEx(process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!memory) throw windows_error("Allocate runtime path");
    SIZE_T written = 0;
    if (!WriteProcessMemory(process, memory, path.c_str(), bytes, &written) || written != bytes) {
        const DWORD error = GetLastError();
        VirtualFreeEx(process, memory, 0, MEM_RELEASE);
        throw windows_error("Copy runtime path", error);
    }
    Handle thread(CreateRemoteThread(process, nullptr, 0, entry, memory, 0, nullptr));
    if (!thread.value) {
        const DWORD error = GetLastError();
        VirtualFreeEx(process, memory, 0, MEM_RELEASE);
        throw windows_error("Load runtime", error);
    }
    const DWORD wait = WaitForSingleObject(thread.value, 30000);
    if (wait != WAIT_OBJECT_0) {
        // The loader may still be reading this buffer. Its process owns it until exit.
        throw std::runtime_error("Runtime loading timed out. The game is still running.");
    }
    VirtualFreeEx(process, memory, 0, MEM_RELEASE);
    // A remote thread's DWORD exit code cannot contain a complete x64 HMODULE.
    if (!remote_module(pid, library.filename().wstring()))
        throw std::runtime_error("Windows did not load EndfieldMapRuntime.dll into the game.");
}

void wait_for_map_ready(HANDLE process, DWORD pid);

struct GameLaunchFailure : std::runtime_error {
    DWORD pid;
    GameLaunchFailure(DWORD process_id, const std::string& message)
        : std::runtime_error("Game PID " + std::to_string(process_id) + ": " + message), pid(process_id) {}
};

void reject_running_game(const fs::path& game) {
    Handle processes(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (processes.value == INVALID_HANDLE_VALUE) throw windows_error("Inspect running games");
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(processes.value, &entry)) return;
    do {
        if (_wcsicmp(entry.szExeFile, L"Endfield.exe") != 0) continue;
        Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID));
        if (!process.value) {
            if (GetLastError() == ERROR_INVALID_PARAMETER) continue;
            throw std::runtime_error("An Endfield process is already running and cannot be inspected.");
        }
        std::wstring path(32768, L'\0');
        DWORD count = static_cast<DWORD>(path.size());
        if (!QueryFullProcessImageNameW(process.value, 0, path.data(), &count)) {
            DWORD exit_code = STILL_ACTIVE;
            if (GetExitCodeProcess(process.value, &exit_code) && exit_code != STILL_ACTIVE) continue;
            throw std::runtime_error("Cannot determine the path of an already running Endfield process.");
        }
        path.resize(count);
        std::error_code error;
        if (_wcsicmp(path.c_str(), game.c_str()) == 0 || fs::equivalent(game, fs::path(path), error))
            throw GameLaunchFailure(entry.th32ProcessID, "This game is already running. Close it normally before starting another session.");
    } while (Process32NextW(processes.value, &entry));
}

DWORD start_game(const fs::path& selected, const std::vector<std::wstring>& arguments, bool direct = false) {
    const fs::path game = fs::canonical(selected);
    if (_wcsicmp(game.filename().c_str(), L"Endfield.exe") != 0)
        throw std::runtime_error("Select Endfield.exe.");
    reject_running_game(game);
#ifdef MAP_INPROCESS_LAUNCHER
    if(auto delay=endfield_map::cooldown::remaining_ms(endfield_map::cooldown::path())){
        output("Waiting "+std::to_string((delay+999)/1000)+" seconds after the previous normal game exit.");
        Sleep(delay);
        reject_running_game(game);
    }
#endif
    const fs::path library = fs::canonical(executable_directory() / L"EndfieldMapRuntime.dll");
    std::wstring command = quote(game.wstring());
    for (const auto& argument : arguments) command += L" " + quote(argument);
    PROCESS_INFORMATION child{};
    std::unique_ptr<endfield_map::OfficialParent> official_parent;
#ifdef MAP_INPROCESS_LAUNCHER
    constexpr DWORD game_flags=CREATE_UNICODE_ENVIRONMENT|CREATE_SUSPENDED;
    constexpr bool suspended=true;
#else
    constexpr DWORD game_flags=CREATE_UNICODE_ENVIRONMENT;
    constexpr bool suspended=false;
#endif
    if (direct) {
        STARTUPINFOW info{};
        info.cb = sizeof(info);
        if (!CreateProcessW(game.c_str(), command.data(), nullptr, nullptr, FALSE,
                game_flags, nullptr, game.parent_path().c_str(), &info, &child))
            throw windows_error("Start Endfield");
    } else {
        const fs::path launcher = endfield_map::detect_official_launcher(game);
        official_parent = std::make_unique<endfield_map::OfficialParent>(launcher);
        output("Official parent PID " + std::to_string(official_parent->pid()));
        child = official_parent->create_game(game, command, game.parent_path(), suspended);
    }
    Handle process(child.hProcess);
    Handle thread(child.hThread);
    output("Created PID " + std::to_string(child.dwProcessId));
      bool primary_suspended=suspended;
    try {
#ifdef MAP_INPROCESS_LAUNCHER
        endfield_map::win32::initialize_process_loader(process.value,child.dwProcessId);
#endif
        load_runtime(process.value, child.dwProcessId, library);
#ifdef MAP_INPROCESS_LAUNCHER
        const auto event_name=L"Local\\EndfieldMap.GraphicsBootstrap."+std::to_wstring(child.dwProcessId);
        const auto deadline=GetTickCount64()+30000;bool graphics_ready=false;
        while(GetTickCount64()<deadline){Handle ready(OpenEventW(SYNCHRONIZE,FALSE,event_name.c_str()));if(ready.value&&WaitForSingleObject(ready.value,0)==WAIT_OBJECT_0){graphics_ready=true;break;}if(WaitForSingleObject(process.value,25)==WAIT_OBJECT_0)break;}
        if(!graphics_ready)throw std::runtime_error("Native graphics bootstrap did not finish before game startup");
        if(ResumeThread(thread.value)==DWORD(-1))throw windows_error("Resume prepared game");
         primary_suspended=false;
#endif
        if (official_parent) wait_for_map_ready(process.value, child.dwProcessId);
    } catch (const std::exception& error) {
#ifdef MAP_INPROCESS_LAUNCHER
        // Only this newly-created, still-suspended primary thread is resumed.
        // Never leave an invisible frozen client after a bootstrap failure.
         if(primary_suspended)ResumeThread(thread.value);
#endif
        throw GameLaunchFailure(child.dwProcessId, error.what());
    }
    output("Map runtime loaded into PID " + std::to_string(child.dwProcessId) + ".");
    return child.dwProcessId;
}

struct ControlView {
    Handle mapping;
    endfield_map::Control* data = nullptr;
    explicit ControlView(DWORD pid, bool writable = false)
        : mapping(OpenFileMappingW(writable ? FILE_MAP_READ | FILE_MAP_WRITE : FILE_MAP_READ,
                                   FALSE, endfield_map::control_name(pid).c_str())) {
        if (!mapping.value) throw windows_error("Open map control");
        data = static_cast<endfield_map::Control*>(MapViewOfFile(mapping.value,
            writable ? FILE_MAP_READ | FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, sizeof(endfield_map::Control)));
        if (!data) throw windows_error("Read map control");
        if (!endfield_map::valid_control(*data, pid)) {
            UnmapViewOfFile(data);
            data = nullptr;
            throw std::runtime_error("The map runtime control version is incompatible.");
        }
    }
    ~ControlView() { if (data) UnmapViewOfFile(data); }
};

endfield_map::Control snapshot(const endfield_map::Control& source) {
    for (int attempt = 0; attempt < 16; ++attempt) {
        const LONG sequence = source.sequence;
        if (sequence & 1) { Sleep(0); continue; }
        MemoryBarrier();
        endfield_map::Control result{};
        std::memcpy(&result, &source, sizeof(result));
        MemoryBarrier();
        if (source.sequence == sequence) return result;
    }
    throw std::runtime_error("Map runtime is updating its status. Retry shortly.");
}

endfield_map::Control read_control(DWORD pid, int desired = -1) {
    Handle process(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!process.value || WaitForSingleObject(process.value, 0) != WAIT_TIMEOUT)
        throw std::runtime_error("The selected game process is no longer running.");
    ControlView view(pid, desired >= 0);
    if (desired >= 0) InterlockedExchange(&view.data->desired_enabled, desired);
    return snapshot(*view.data);
}

void wait_for_map_ready(HANDLE process, DWORD pid) {
    // Keep our official parent alive through the client's startup checks and
    // managed initialization. It is our own suspended process, never the user's
    // running launcher. The parent is disposed only after this function returns.
    const ULONGLONG deadline = GetTickCount64() + 180000;
    while (GetTickCount64() < deadline) {
        if (WaitForSingleObject(process, 100) == WAIT_OBJECT_0)
            throw std::runtime_error("The game exited during initialization.");
        endfield_map::Control current{};
        try { ControlView view(pid); current = snapshot(*view.data); }
        catch (const std::exception&) { continue; }
        const auto state = static_cast<endfield_map::RuntimeState>(current.state);
        if (state == endfield_map::RuntimeState::Failed)
            throw std::runtime_error(std::string(current.message, strnlen(current.message, sizeof(current.message))));
        if (state == endfield_map::RuntimeState::Running || state == endfield_map::RuntimeState::Disabled) {
            if (WaitForSingleObject(process, 3500) == WAIT_OBJECT_0)
                throw std::runtime_error("The game exited after managed initialization.");
            return;
        }
    }
    throw std::runtime_error("Map initialization timed out. The game process was left running.");
}

std::string status_text(DWORD pid, int desired = -1) {
    const auto current = read_control(pid, desired);
    const size_t size = strnlen(current.message, sizeof(current.message));
    return "PID " + std::to_string(pid) + " | state=" + std::to_string(current.state) +
        " | enabled=" + std::to_string(current.desired_enabled) + " | samples=" +
        std::to_string(current.samples) + " | " + std::string(current.message, size);
}

DWORD find_running_runtime() {
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (snapshot.value == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    DWORD found = 0;
    if (!Process32FirstW(snapshot.value, &entry)) return 0;
    do {
        if (_wcsicmp(entry.szExeFile, L"Endfield.exe") != 0) continue;
        try {
            ControlView view(entry.th32ProcessID);
            if (found) return 0;
            found = entry.th32ProcessID;
        } catch (const std::exception&) {}
    } while (Process32NextW(snapshot.value, &entry));
    return found;
}

namespace graphics = endfield_map::launcher_graphics;
constexpr int kBrowse = 100, kStart = 101, kEnable = 102, kDisable = 103, kVulkan = 104, kDx11 = 105;
constexpr UINT kLaunchResult = WM_APP + 1;
struct LaunchResult { DWORD pid = 0; std::wstring error; };
struct WindowState {
    HWND path = nullptr, status = nullptr, start = nullptr, enable = nullptr, disable = nullptr;
    HWND vulkan = nullptr, dx11 = nullptr;
    graphics::Backend backend = graphics::Backend::vulkan;
    DWORD pid = 0;
    bool launching = false;
};

void refresh(WindowState& state) {
    if (state.launching) return;
    if (!state.pid) state.pid = find_running_runtime();
    bool running = false, controllable = false;
    std::wstring text = GetWindowTextLengthW(state.path) > 0
        ? L"游戏路径已就绪，点击“启动游戏与地图”。"
        : L"未找到已安装的游戏，请浏览选择 Endfield.exe。";
    if (state.pid) {
        Handle process(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, state.pid));
        const DWORD open_error = process.value ? ERROR_SUCCESS : GetLastError();
        if ((!process.value && open_error == ERROR_INVALID_PARAMETER) ||
            (process.value && WaitForSingleObject(process.value, 0) == WAIT_OBJECT_0)) state.pid = 0;
        else running = true;
    }
    if (state.pid) {
        try {
            const auto current = read_control(state.pid);
            controllable = true;
            switch (static_cast<endfield_map::RuntimeState>(current.state)) {
                case endfield_map::RuntimeState::Starting: text = L"正在等待游戏初始化…"; break;
                case endfield_map::RuntimeState::Ready: text = L"地图已就绪，正在等待角色进入场景。"; break;
                case endfield_map::RuntimeState::Running: text = L"地图正在运行。"; break;
                case endfield_map::RuntimeState::Disabled: text = L"地图已停用。"; break;
                case endfield_map::RuntimeState::Failed:
                    text = L"地图运行失败。\r\n" + wide(std::string(current.message, strnlen(current.message, sizeof(current.message))));
                    break;
                default: text = L"等待地图状态…"; break;
            }
        }
        catch (const std::exception& error) {
            text = L"游戏进程仍在运行，地图控制尚未连接。\r\n" + wide(error.what());
        }
    }
    SetWindowTextW(state.status, text.c_str());
    EnableWindow(state.start, !running);
    EnableWindow(state.enable, controllable);
    EnableWindow(state.disable, controllable);
    EnableWindow(state.vulkan, TRUE);
    EnableWindow(state.dx11, TRUE);
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* state = reinterpret_cast<WindowState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_CREATE) {
        state = new WindowState;
        state->backend = graphics::load();
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        auto control = [&](const wchar_t* klass, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id) {
            HWND child = CreateWindowExW(0, klass, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h,
                window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
            return child;
        };
        control(L"STATIC", L"游戏程序", 0, 20, 20, 120, 22, 0);
        const auto detected = endfield_map::installed_games();
        state->path = control(L"COMBOBOX", L"", WS_VSCROLL | CBS_DROPDOWN | CBS_AUTOHSCROLL,
                              20, 48, 430, 180, 0);
        for (const auto& game : detected)
            SendMessageW(state->path, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(game.c_str()));
        if (!detected.empty()) SendMessageW(state->path, CB_SETCURSEL, 0, 0);
        control(L"BUTTON", L"浏览…", BS_PUSHBUTTON, 465, 48, 100, 28, kBrowse);
        control(L"STATIC", L"图形接口", 0, 20, 99, 85, 22, 0);
        state->vulkan = control(L"BUTTON", L"Vulkan", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP,
                                110, 94, 100, 28, kVulkan);
        state->dx11 = control(L"BUTTON", L"DX11", BS_AUTORADIOBUTTON | WS_TABSTOP,
                              220, 94, 100, 28, kDx11);
        CheckRadioButton(window, kVulkan, kDx11,
                         state->backend == graphics::Backend::dx11 ? kDx11 : kVulkan);
        control(L"STATIC", L"自动记住选择，下次启动时生效。\r\n需要 Windows 自动 HDR 时请选择 DX11。",
                SS_LEFT, 20, 132, 545, 36, 0);
        state->start = control(L"BUTTON", L"启动游戏与地图", BS_PUSHBUTTON | WS_GROUP | WS_TABSTOP,
                               20, 184, 175, 34, kStart);
        state->enable = control(L"BUTTON", L"启用地图", BS_PUSHBUTTON | WS_TABSTOP, 210, 184, 130, 34, kEnable);
        state->disable = control(L"BUTTON", L"停用地图", BS_PUSHBUTTON | WS_TABSTOP, 355, 184, 130, 34, kDisable);
        state->status = control(L"STATIC", L"", SS_LEFT, 20, 238, 545, 65, 0);
        SetTimer(window, 1, 500, nullptr);
        refresh(*state);
        return 0;
    }
    if (!state) return DefWindowProcW(window, message, wparam, lparam);
    if (message == WM_TIMER) { refresh(*state); return 0; }
    if (message == WM_COMMAND) {
        const int id = LOWORD(wparam);
        if (id == kBrowse) {
            wchar_t file[32768]{};
            OPENFILENAMEW open{};
            open.lStructSize = sizeof(open);
            open.hwndOwner = window;
            open.lpstrFilter = L"Endfield.exe\0Endfield.exe\0";
            open.lpstrFile = file;
            open.nMaxFile = 32768;
            open.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileNameW(&open)) SetWindowTextW(state->path, file);
        } else if ((id == kVulkan || id == kDx11) && HIWORD(wparam) == BN_CLICKED) {
            if (!state->launching) {
                const auto selected = id == kDx11 ? graphics::Backend::dx11 : graphics::Backend::vulkan;
                try { graphics::save(selected); state->backend = selected; }
                catch (const std::exception& error) {
                    MessageBoxW(window, wide(error.what()).c_str(), L"图形接口设置保存失败", MB_OK | MB_ICONERROR);
                }
            }
            CheckRadioButton(window, kVulkan, kDx11,
                             state->backend == graphics::Backend::dx11 ? kDx11 : kVulkan);
        } else if (id == kStart && !state->launching) {
            std::wstring selected(GetWindowTextLengthW(state->path) + 1, L'\0');
            GetWindowTextW(state->path, selected.data(), static_cast<int>(selected.size()));
            selected.resize(wcslen(selected.c_str()));
            state->launching = true;
            EnableWindow(state->start, FALSE);
            EnableWindow(state->vulkan, FALSE);
            EnableWindow(state->dx11, FALSE);
            const auto game_arguments = graphics::arguments(state->backend);
            const auto launching = std::wstring(L"正在以 ") + graphics::name(state->backend) +
                L" 启动游戏，并等待地图初始化…";
            SetWindowTextW(state->status, launching.c_str());
            std::thread([window, selected, game_arguments] {
                auto result = std::make_unique<LaunchResult>();
                try { result->pid = start_game(selected, game_arguments); }
                catch (const GameLaunchFailure& error) { result->pid = error.pid; result->error = wide(error.what()); }
                catch (const std::exception& error) { result->error = wide(error.what()); }
                if (PostMessageW(window, kLaunchResult, 0, reinterpret_cast<LPARAM>(result.get()))) result.release();
            }).detach();
        } else if (id == kEnable || id == kDisable) {
            try { status_text(state->pid, id == kEnable ? 1 : 0); refresh(*state); }
            catch (const std::exception& error) { MessageBoxW(window, wide(error.what()).c_str(), L"地图控制失败", MB_OK | MB_ICONERROR); }
        }
        return 0;
    }
    if (message == kLaunchResult) {
        std::unique_ptr<LaunchResult> result(reinterpret_cast<LaunchResult*>(lparam));
        state->launching = false;
        state->pid = result->pid;
        refresh(*state);
        if (!result->error.empty()) MessageBoxW(window, result->error.c_str(), L"地图启动失败", MB_OK | MB_ICONERROR);
        return 0;
    }
    if (message == WM_CLOSE) {
        if (state->launching) {
            SetWindowTextW(state->status, L"正在完成启动，请稍候。启动完成后可关闭此窗口。" );
            return 0;
        }
        DestroyWindow(window);
        return 0;
    }
    if (message == WM_DESTROY) {
        KillTimer(window, 1);
        delete state;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

int show_window(HINSTANCE instance) {
    WNDCLASSW klass{};
    klass.lpfnWndProc = window_proc;
    klass.hInstance = instance;
    klass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    klass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    klass.lpszClassName = L"EndfieldMapLauncher.v1";
    if (!RegisterClassW(&klass)) throw windows_error("Register map window");
    HWND window = CreateWindowExW(0, klass.lpszClassName, L"终末地结构地图", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 605, 355, nullptr, nullptr, instance, nullptr);
    if (!window) throw windows_error("Create map window");
    ShowWindow(window, SW_SHOWNORMAL);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 1;
    std::vector<std::wstring> arguments(argv + 1, argv + argc);
    LocalFree(argv);
#ifdef MAP_INPROCESS_LAUNCHER
    // Internal resource mode must never open the controller, request elevation,
    // or launch a game, including when inherited arguments are malformed.
    if (!arguments.empty() && arguments[0] == L"--worker")
        return endfield_map::assets::worker_main(arguments);
#endif
    try {
        if (arguments.empty()) {
            if (!is_elevated()) { open_elevated_window(); return 0; }
            return show_window(instance);
        }
        if (arguments[0] == L"--help") {
            output("EndfieldMap.exe --game <Endfield.exe> [-- <game arguments>]\nEndfieldMap.exe --pid <PID> --enable|--disable|--status\nEndfieldMap.exe --detect-game\nEndfieldMap.exe --detect-launcher [Endfield.exe]\nEndfieldMap.exe --direct-game <Endfield.exe> [-- <game arguments>]\n--game uses the installed, signed official Games.exe parent.\n--direct-game is for the development offline client only.\nDetection commands do not start any process.\nGame launch requires an administrator terminal.\nRun without arguments to open the map controller with automatic game path detection and the standard Windows UAC prompt.");
            return 0;
        }
        if (arguments[0] == L"--detect-game" && arguments.size() == 1) {
            const fs::path game = endfield_map::detect_installed_game();
            if (game.empty()) { output("No installed Endfield client was found.", true); return 2; }
            const auto path = game.u8string();
            output(std::string(path.begin(), path.end()));
            return 0;
        }
        if (arguments[0] == L"--detect-launcher" && arguments.size() <= 2) {
            const fs::path game = arguments.size() == 2 ? fs::path(arguments[1]) : endfield_map::detect_installed_game();
            const auto path = endfield_map::detect_official_launcher(game).u8string();
            output(std::string(path.begin(), path.end()));
            return 0;
        }
        if ((arguments[0] == L"--game" || arguments[0] == L"--direct-game") && arguments.size() >= 2) {
            if (arguments.size() > 2 && arguments[2] != L"--") throw std::runtime_error("Use -- before game arguments.");
            std::vector<std::wstring> game_arguments;
            if (arguments.size() > 3) game_arguments.assign(arguments.begin() + 3, arguments.end());
            start_game(arguments[1], game_arguments, arguments[0] == L"--direct-game");
            return 0;
        }
        if (arguments[0] == L"--pid" && arguments.size() == 3) {
            size_t consumed = 0;
            const auto value = std::stoull(arguments[1], &consumed);
            if (consumed != arguments[1].size() || !value || value > MAXDWORD)
                throw std::runtime_error("Invalid game PID.");
            int desired = -1;
            if (arguments[2] == L"--enable") desired = 1;
            else if (arguments[2] == L"--disable") desired = 0;
            else if (arguments[2] != L"--status") throw std::runtime_error("Expected --enable, --disable or --status.");
            output(status_text(static_cast<DWORD>(value), desired));
            return 0;
        }
        throw std::runtime_error("Invalid arguments. Run EndfieldMap.exe --help for usage.");
    } catch (const std::exception& error) {
        output(error.what(), true);
        if (arguments.empty()) MessageBoxW(nullptr, wide(error.what()).c_str(), L"终末地结构地图", MB_OK | MB_ICONERROR);
        return 1;
    }
}
