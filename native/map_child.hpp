#pragma once
#include "win32_raii.hpp"
#include <bcrypt.h>
#include <cstdint>

namespace endfield_map::win32 {
// Only these four handles cross the process boundary. Both children use
// the game handle for lifetime checks and installation discovery.
template <class Shared> struct Child {
    Handle job, mapping, command, response, parent, process;
    win32::Mapping view;
    Shared *shared = nullptr;
    DWORD pid = 0;
    Child(const wchar_t *mode, DWORD game_pid, unsigned magic, unsigned version, bool background,
          HANDLE game = nullptr) {
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        job = Handle(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (background)
            limit.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        limit.ProcessMemoryLimit = 2ull * 1024 * 1024 * 1024;
        win32::check(
            job.h && SetInformationJobObject(job.h, JobObjectExtendedLimitInformation, &limit, sizeof(limit)),
            "Create map process lifetime");
        mapping =
            Handle(CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(Shared), nullptr));
        command = Handle(CreateEventW(&sa, FALSE, FALSE, nullptr));
        response = Handle(CreateEventW(&sa, FALSE, FALSE, nullptr));
        win32::check(mapping.h && command.h && response.h, "Create worker channel");
        view.p = MapViewOfFile(mapping.h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared));
        win32::check(view.p != nullptr, "Map worker channel");
        shared = static_cast<Shared *>(view.p);
        // Only the header and used payload pages are committed/touched.
        shared->signature = magic;
        shared->protocol = version;
        shared->size = sizeof(Shared);
        shared->owner_pid = game_pid;
        win32::check(BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&shared->session),
                                     sizeof(shared->session), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0 &&
                         shared->session,
                     "Create worker session");
        if (game) {
            win32::check(DuplicateHandle(GetCurrentProcess(), game, GetCurrentProcess(), &parent.h, 0, TRUE,
                                         DUPLICATE_SAME_ACCESS) != FALSE,
                         "Pass game lifetime handle");
        } else {
            parent = Handle(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, TRUE, game_pid));
        }
        win32::check(parent.h != nullptr, "Create parent lifetime handle");
        HANDLE inherited[]{mapping.h, command.h, response.h, parent.h};
        win32::Attributes attributes(2);
        attributes.set(PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited));
        attributes.set(PROC_THREAD_ATTRIBUTE_JOB_LIST, &job.h, sizeof(job.h));
        auto exe = win32::self_path().parent_path() / L"EndfieldMap.exe";
        // Hold a read-only, non-replaceable handle through CreateProcess to close
        // the executable replacement race. No path is accepted from a game asset.
        Handle executable(CreateFileW(exe.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        win32::check(executable.h && GetFileInformationByHandle(executable.h, &info) &&
                         !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT),
                     "Open packaged map process");
        std::wstring args = L"\"" + exe.wstring() + L"\" " + mode;
        for (auto h : inherited)
            args += L" " + std::to_wstring(reinterpret_cast<std::uintptr_t>(h));
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = background ? STARTF_USESHOWWINDOW : 0;
        startup.StartupInfo.wShowWindow = SW_HIDE;
        startup.lpAttributeList = attributes.data;
        PROCESS_INFORMATION child{};
        win32::check(
            CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, TRUE,
                           EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                           nullptr, exe.parent_path().c_str(), &startup.StartupInfo, &child),
            "Start native map process");
        process = Handle(child.hProcess);
        Handle thread(child.hThread);
        pid = child.dwProcessId;
        for (auto h : inherited)
            SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);
    }
    ~Child() {
        if (shared) {
            InterlockedExchange(&shared->stop, 1);
            SetEvent(command.h);
        }
        if (process.h)
            WaitForSingleObject(process.h, 1000);
        job.reset();
        if (process.h)
            WaitForSingleObject(process.h, 1000);
    }
    Child(const Child &) = delete;
    Child &operator=(const Child &) = delete;
};
} // namespace endfield_map::win32
