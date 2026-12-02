#pragma once
#include "win32_raii.hpp"
#include <tlhelp32.h>
#include <psapi.h>

namespace endfield_map::win32 {
inline HMODULE find_module(HANDLE process, DWORD pid, const std::wstring &name) {
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid));
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (snapshot.h && Module32FirstW(snapshot.h, &entry))
        do {
            if (_wcsicmp(entry.szModule, name.c_str()) == 0)
                return entry.hModule;
        } while (Module32NextW(snapshot.h, &entry));
    // A CREATE_SUSPENDED process has not built its PEB loader list yet. Locate
    // already mapped system images through the documented virtual-memory API.
    MEMORY_BASIC_INFORMATION region{};
    std::uintptr_t address = 0;
    while (VirtualQueryEx(process, reinterpret_cast<void *>(address), &region, sizeof(region)) ==
           sizeof(region)) {
        auto next = reinterpret_cast<std::uintptr_t>(region.BaseAddress) + region.RegionSize;
        if (next <= address)
            break;
        address = next;
        if (region.Type != MEM_IMAGE || region.BaseAddress != region.AllocationBase)
            continue;
        wchar_t path[32768]{};
        if (K32GetMappedFileNameW(process, region.AllocationBase, path, 32768) &&
            _wcsicmp(std::filesystem::path(path).filename().c_str(), name.c_str()) == 0)
            return static_cast<HMODULE>(region.AllocationBase);
    }
    return nullptr;
}
inline LPTHREAD_START_ROUTINE system_export(HANDLE process, DWORD pid, const wchar_t *module_name,
                                            const char *name) {
    auto local = GetModuleHandleW(module_name);
    auto symbol = GetProcAddress(local, name);
    check(symbol != nullptr, "Resolve system loader entry");
    HMODULE owner = nullptr;
    check(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                 GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             reinterpret_cast<LPCWSTR>(symbol), &owner),
          "Resolve system entry module");
    auto remote = find_module(process, pid, module_path(owner).filename().wstring());
    check(remote != nullptr, "Locate remote system image");
    return reinterpret_cast<LPTHREAD_START_ROUTINE>(reinterpret_cast<std::uintptr_t>(remote) +
                                                    reinterpret_cast<std::uintptr_t>(symbol) -
                                                    reinterpret_cast<std::uintptr_t>(owner));
}
inline void initialize_process_loader(HANDLE process, DWORD pid) {
    // A disposable thread runs Windows' normal process loader and exits in
    // ntdll. The primary thread remains suspended; no game entry point executes.
    auto exit_thread = system_export(process, pid, L"ntdll.dll", "RtlExitUserThread");
    Handle initialization(CreateRemoteThread(process, nullptr, 0, exit_thread, nullptr, 0, nullptr));
    check(initialization.h != nullptr, "Initialize suspended process loader");
    check(WaitForSingleObject(initialization.h, 30000) == WAIT_OBJECT_0, "Wait for suspended process loader");
    check(find_module(process, pid, L"kernel32.dll") != nullptr, "Verify initialized Windows loader");
}
} // namespace endfield_map::win32
