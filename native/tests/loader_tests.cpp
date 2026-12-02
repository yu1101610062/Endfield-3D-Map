#include "remote_loader.hpp"
#include <iostream>
int wmain(int argc, wchar_t **) {
    if (argc > 1) {
        Sleep(30000);
        return 0;
    }
    using namespace endfield_map::win32;
    try {
        auto exe = module_path(nullptr);
        auto command = L"\"" + exe.wstring() + L"\" --child";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        check(CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE,
                             CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, exe.parent_path().c_str(), &si,
                             &pi),
              "Create owned test process");
        Handle process(pi.hProcess), thread(pi.hThread);
        struct StopOwned {
            HANDLE process;
            ~StopOwned() {
                TerminateProcess(process, 0);
                WaitForSingleObject(process, 5000);
            }
        } stop{pi.hProcess};
        initialize_process_loader(process.h, pi.dwProcessId);
        auto loader = system_export(process.h, pi.dwProcessId, L"kernel32.dll", "LoadLibraryW");
        check(loader != nullptr, "Resolve initialized remote loader");
        auto count = ResumeThread(thread.h);
        check(count == 1, "Primary thread must stay suspended through initialization");
        std::cout << "Suspended loader bootstrap passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
