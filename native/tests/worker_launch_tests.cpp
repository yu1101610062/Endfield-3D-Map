#include "win32_raii.hpp"
#include "worker_protocol.hpp"
#include <iostream>
#include <span>

using namespace endfield_map;
using win32::Handle;
namespace {
void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}
Handle launch(const std::filesystem::path &exe, const std::wstring &arguments, HANDLE job,
              std::span<HANDLE> inherited = {}) {
    win32::Attributes attributes(inherited.empty() ? 1 : 2);
    attributes.set(PROC_THREAD_ATTRIBUTE_JOB_LIST, &job, sizeof(job));
    if (!inherited.empty())
        attributes.set(PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(), inherited.size_bytes());
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
    startup.StartupInfo.wShowWindow = SW_HIDE;
    startup.lpAttributeList = attributes.data;
    auto command = L"\"" + exe.wstring() + L"\" " + arguments;
    PROCESS_INFORMATION child{};
    win32::check(CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, !inherited.empty(),
                                EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                                nullptr, exe.parent_path().c_str(), &startup.StartupInfo, &child),
                 "Launch shared executable worker");
    Handle thread(child.hThread);
    return Handle(child.hProcess);
}
void expect_exit(HANDLE process, DWORD expected) {
    require(WaitForSingleObject(process, 5000) == WAIT_OBJECT_0,
            "Worker opened a window, prompted, or failed to exit");
    DWORD result = 0;
    win32::check(GetExitCodeProcess(process, &result), "Read worker result");
    require(result == expected, "Unexpected worker exit code");
}
} // namespace
int wmain(int argc, wchar_t **argv) {
    try {
        require(argc == 2, "Pass the packaged EndfieldMap.exe path");
        std::filesystem::path exe = std::filesystem::absolute(argv[1]);
        Handle job(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        win32::check(
            job.h && SetInformationJobObject(job.h, JobObjectExtendedLimitInformation, &limit, sizeof(limit)),
            "Create test child lifetime");
        // A broken internal invocation must exit quietly, never enter the GUI or UAC path.
        for (const auto *arguments :
             {L"--display", L"--display 1 2 3 4", L"--worker", L"--worker 1 2 3", L"--worker 1 2 3 4 5", L"--worker 0 0 0 0",
              L"--worker 1x 2 3 4", L"--worker +1 2 3 4", L"--worker -1 2 3 4",
              L"--worker 18446744073709551616 2 3 4", L"--worker 1 2 3 4"}) {
            auto child = launch(exe, arguments, job.h);
            expect_exit(child.h, 2);
        }
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        Handle mapping(
            CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(ipc::Shared), nullptr));
        Handle command(CreateEventW(&sa, FALSE, FALSE, nullptr));
        Handle response(CreateEventW(&sa, FALSE, FALSE, nullptr));
        Handle parent(
            OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, TRUE, GetCurrentProcessId()));
        win32::check(mapping.h && command.h && response.h && parent.h, "Create inherited test channel");
        win32::Mapping view;
        view.p = MapViewOfFile(mapping.h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(ipc::Shared));
        win32::check(view.p != nullptr, "Map test channel");
        auto &shared = *static_cast<ipc::Shared *>(view.p);
        shared.signature = ipc::magic;
        shared.protocol = ipc::version;
        shared.size = sizeof(shared);
        shared.owner_pid = GetCurrentProcessId();
        shared.session = 1;
        HANDLE inherited[]{mapping.h, command.h, response.h, parent.h};
        std::wstring arguments = L"--worker";
        for (auto handle : inherited)
            arguments += L" " + std::to_wstring(reinterpret_cast<std::uintptr_t>(handle));
        {
            auto child = launch(exe, arguments, job.h, inherited);
            require(WaitForSingleObject(child.h, 300) == WAIT_TIMEOUT,
                    "Shared executable failed to enter background worker mode");
            InterlockedExchange(&shared.stop, 1);
            SetEvent(command.h);
            expect_exit(child.h, 0);
        }
        InterlockedExchange(&shared.stop, 0);
        shared.owner_pid = 0;
        {
            auto child = launch(exe, arguments, job.h, inherited);
            expect_exit(child.h, 4);
        }
        shared.owner_pid = GetCurrentProcessId();
        shared.protocol = 0;
        {
            auto child = launch(exe, arguments, job.h, inherited);
            expect_exit(child.h, 3);
        }
        std::cout << "Single executable worker dispatch, inherited IPC, stop and validation passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
