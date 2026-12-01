#pragma once
// The map host owns exactly its bundled desktop map. No command, executable path
// or environment setting is accepted from the game, packets or the manifest.
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <bcrypt.h>
#include <array>
#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <filesystem>
#include <string>
#include <stdexcept>
#include <vector>
#include <unordered_set>
#include <utility>
#include "hud_integrity.hpp"

namespace probe {
namespace hud_detail {
class Handle {
public:
    HANDLE h = nullptr;
    Handle() = default;
    explicit Handle(HANDLE value) : h(value == INVALID_HANDLE_VALUE ? nullptr : value) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : h(std::exchange(other.h, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) { reset(); h = std::exchange(other.h, nullptr); }
        return *this;
    }
    void reset() { if (h) CloseHandle(std::exchange(h, nullptr)); }
};

inline void require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

class AttributeList {
    std::vector<BYTE> storage;
public:
    LPPROC_THREAD_ATTRIBUTE_LIST ptr;
    AttributeList() {
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 2, 0, &bytes);
        storage.resize(bytes);
        ptr = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        require(InitializeProcThreadAttributeList(ptr, 2, 0, &bytes), "Cannot prepare child attributes");
    }
    ~AttributeList() { DeleteProcThreadAttributeList(ptr); }
};

class DigestProvider {
public:
    BCRYPT_ALG_HANDLE alg = nullptr;
    DigestProvider() {
        require(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0,
                "Cannot open SHA-256");
    }
    ~DigestProvider() { BCryptCloseAlgorithmProvider(alg, 0); }
    std::array<BYTE, 32> read(HANDLE file) const {
        BCRYPT_HASH_HANDLE hash = nullptr;
        require(BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0, "Cannot initialize SHA-256");
        struct Cleanup { BCRYPT_HASH_HANDLE h; ~Cleanup() { BCryptDestroyHash(h); } } cleanup{hash};
        std::array<BYTE, 65536> block;
        for (;;) {
            DWORD count = 0;
            require(ReadFile(file, block.data(), static_cast<DWORD>(block.size()), &count, nullptr),
                    "Cannot read bundled HUD file");
            if (!count) break;
            require(BCryptHashData(hash, block.data(), count, 0) == 0, "Cannot hash HUD file");
        }
        std::array<BYTE,32> value{};
        require(BCryptFinishHash(hash, value.data(), static_cast<ULONG>(value.size()), 0) == 0,
                "Cannot finish SHA-256");
        return value;
    }
};

inline std::vector<Handle> verify_bundle(const std::filesystem::path& folder) {
    std::vector<Handle> locks;
    std::unordered_set<std::wstring> expected;
    DigestProvider digest;
    auto attributes = GetFileAttributesW(folder.c_str());
    require(attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) &&
            !(attributes & FILE_ATTRIBUTE_REPARSE_POINT), "Missing or redirected HUD directory");
    for (const auto& entry : hud_package::files) {
        auto relative = std::filesystem::path(entry.path);
        expected.insert(relative.generic_wstring());
    }
    // Reject unexpected executables/DLLs and package search-path overrides as
    // well as junctions. The release is a self-contained read-only directory.
    for (const auto& entry : std::filesystem::recursive_directory_iterator(folder)) {
        DWORD a = GetFileAttributesW(entry.path().c_str());
        require(a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_REPARSE_POINT),
                "Redirected HUD package entry");
        if (!(a & FILE_ATTRIBUTE_DIRECTORY) &&
            !expected.contains(entry.path().lexically_relative(folder).generic_wstring())) {
            auto ext = entry.path().extension().wstring();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](wchar_t c){ return std::towlower(c); });
            // Player-exported snapshots and plain notes do not change the program.
            require(ext == L".png" || ext == L".jpg" || ext == L".txt" || ext == L".md" ||
                    entry.path().filename() == L"desktop.ini", "Unexpected software in the HUD directory");
        }
    }
    for (const auto& entry : hud_package::files) {
        auto full = folder / std::filesystem::path(entry.path);
        Handle file(CreateFileW(full.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        LARGE_INTEGER size{};
        BY_HANDLE_FILE_INFORMATION info{};
        require(file.h && GetFileInformationByHandle(file.h, &info) &&
                !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && GetFileSizeEx(file.h, &size) &&
                size.QuadPart == entry.size && digest.read(file.h) == entry.sha256,
                "Bundled HUD file missing or changed");
        locks.emplace_back(std::move(file));
    }
    return locks;
}
} // namespace hud_detail

enum class HudOwner { zml, standalone };

class HudPresentation {
    using Handle = hud_detail::Handle;
    std::filesystem::path folder;
    std::wstring session;
    HudOwner owner;
    Handle job, writer, process;
    std::vector<Handle> files;
    ULONGLONG retry_at = 0;
    std::string error;

    void start() {
        using hud_detail::require;
        auto pinned = hud_detail::verify_bundle(folder);
        Handle scope(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        require(scope.h && SetInformationJobObject(scope.h, JobObjectExtendedLimitInformation,
                &limits, sizeof(limits)), "Cannot create HUD lifetime job");

        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE read = nullptr, write = nullptr;
        require(CreatePipe(&read, &write, &sa, 0), "Cannot create HUD lifetime pipe");
        Handle input(read), output(write);
        require(SetHandleInformation(output.h, HANDLE_FLAG_INHERIT, 0), "Cannot isolate HUD control handle");
        Handle nul(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        require(nul.h != nullptr, "Cannot initialize HUD output");

        hud_detail::AttributeList attributes;
        HANDLE inherited[] = {input.h, nul.h};
        require(UpdateProcThreadAttribute(attributes.ptr, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
                    sizeof(inherited), nullptr, nullptr), "Cannot isolate child handles");
        // Atomic job membership covers even a host crash during process creation.
        require(UpdateProcThreadAttribute(attributes.ptr, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &scope.h,
                    sizeof(scope.h), nullptr, nullptr), "Cannot bind HUD lifetime to its mod");
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        startup.StartupInfo.wShowWindow = SW_HIDE;
        startup.StartupInfo.hStdInput = input.h;
        startup.StartupInfo.hStdOutput = startup.StartupInfo.hStdError = nul.h;
        startup.lpAttributeList = attributes.ptr;
        PROCESS_INFORMATION child{};
        auto exe = folder / L"EndfieldMapHUD.exe";
        const bool standalone = owner == HudOwner::standalone;
        std::wstring args = L"\"" + exe.wstring() + L"\"" +
                            (standalone ? L" --map-owner " : L" --zml-owner ") +
                            std::to_wstring(GetCurrentProcessId()) +
                            (standalone ? L" --map-session " : L" --zml-session ") + session;
        require(CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT |
                    CREATE_NO_WINDOW, nullptr, folder.c_str(), &startup.StartupInfo, &child),
                "Cannot open the packaged map window");
        Handle thread(child.hThread);
        process = Handle(child.hProcess);
        job = std::move(scope);
        writer = std::move(output);
        files = std::move(pinned);
    }
    void stop() {
        writer.reset(); // EOF requests graceful cleanup of the overlay and capture.
        if (process.h) WaitForSingleObject(process.h, 1200);
        job.reset();    // Covers a stuck child or any remaining map-reader subprocess.
        if (process.h) WaitForSingleObject(process.h, 1000);
        process.reset();
        files.clear();
    }
public:
    HudPresentation(const std::filesystem::path& mod, const std::string& id, HudOwner owner = HudOwner::zml) :
        folder(std::filesystem::absolute(mod) / L"hud"), session(id.begin(), id.end()), owner(owner) {
        hud_detail::require(!id.empty() && id.size() < 64 &&
            id.find_first_not_of("0123456789-") == std::string::npos, "Invalid HUD session identity");
    }
    ~HudPresentation() { stop(); }
    const std::string& last_error() const { return error; }
    void update(bool active) {
        if (!active) {
            if (process.h) stop();
            retry_at = 0;
            error.clear();
            return;
        }
        if (process.h) {
            if (WaitForSingleObject(process.h, 0) == WAIT_TIMEOUT) return;
            stop();
            error = "HUD process exited while its mod was active";
            retry_at = GetTickCount64() + 10000;
        }
        if (GetTickCount64() < retry_at) return;
        try { start(); error.clear(); }
        catch (const std::exception& e) { error = e.what(); retry_at = GetTickCount64()+10000; }
    }
};
} // namespace probe
