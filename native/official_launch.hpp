#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <softpub.h>
#include "game_discovery.hpp"
#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// Link with wintrust.lib and crypt32.lib. This code verifies an installed
// publisher-signed Games.exe and creates an owned, never-resumed parent process.
// It neither changes launcher files nor opens an existing launcher for termination.
namespace endfield_map {
namespace official_launch {
namespace fs = std::filesystem;

inline std::string utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
                                         static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (!count) throw std::runtime_error("Cannot encode a launcher path");
    std::string result(count, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
                        result.data(), count, nullptr, nullptr);
    return result;
}

inline std::runtime_error windows_error(const std::string& operation, DWORD code = GetLastError()) {
    return std::runtime_error(operation + " failed (Windows error " + std::to_string(code) + ")");
}

struct Handle {
    HANDLE value = nullptr;
    explicit Handle(HANDLE handle = nullptr) : value(handle == INVALID_HANDLE_VALUE ? nullptr : handle) {}
    ~Handle() { if (value) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : value(std::exchange(other.value, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) {
            if (value) CloseHandle(value);
            value = std::exchange(other.value, nullptr);
        }
        return *this;
    }
};

inline std::wstring quote(const std::wstring& text) {
    std::wstring result = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t ch : text) {
        if (ch == L'\\') { ++backslashes; continue; }
        result.append(ch == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
        result += ch;
        backslashes = 0;
    }
    result.append(backslashes * 2, L'\\');
    return result + L'"';
}

inline std::wstring verified_publisher(const fs::path& path, HANDLE file) {
    WINTRUST_FILE_INFO file_info{};
    file_info.cbStruct = sizeof(file_info);
    file_info.pcwszFilePath = path.c_str();
    file_info.hFile = file;
    WINTRUST_DATA trust{};
    trust.cbStruct = sizeof(trust);
    trust.dwUIChoice = WTD_UI_NONE;
    trust.fdwRevocationChecks = WTD_REVOKE_NONE;
    trust.dwUnionChoice = WTD_CHOICE_FILE;
    trust.pFile = &file_info;
    trust.dwStateAction = WTD_STATEACTION_VERIFY;
    // Use the local Windows trust store. Discovery does not make network calls.
    trust.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE;
    GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG result = WinVerifyTrust(reinterpret_cast<HWND>(INVALID_HANDLE_VALUE), &policy, &trust);
    struct TrustCleanup {
        GUID& policy;
        WINTRUST_DATA& trust;
        ~TrustCleanup() {
            trust.dwStateAction = WTD_STATEACTION_CLOSE;
            WinVerifyTrust(reinterpret_cast<HWND>(INVALID_HANDLE_VALUE), &policy, &trust);
        }
    } cleanup{policy, trust};
    if (result != ERROR_SUCCESS) {
        std::ostringstream message;
        message << "Authenticode validation failed for " << utf8(path.wstring()) << " (0x"
                << std::hex << static_cast<std::uint32_t>(result) << ')';
        throw std::runtime_error(message.str());
    }
    auto* provider = WTHelperProvDataFromStateData(trust.hWVTStateData);
    auto* signer = provider ? WTHelperGetProvSignerFromChain(provider, 0, FALSE, 0) : nullptr;
    PCCERT_CONTEXT certificate = signer && signer->csCertChain ? signer->pasCertChain[0].pCert : nullptr;
    if (!certificate) throw std::runtime_error("Authenticode did not expose its verified signer");
    auto* oid = const_cast<char*>(szOID_ORGANIZATION_NAME);
    const DWORD length = CertGetNameStringW(certificate, CERT_NAME_ATTR_TYPE, 0, oid, nullptr, 0);
    if (length < 2 || length > 4096) throw std::runtime_error("Launcher signer has no organization field");
    std::wstring organization(length, L'\0');
    if (CertGetNameStringW(certificate, CERT_NAME_ATTR_TYPE, 0, oid, organization.data(), length) != length)
        throw windows_error("Read launcher signer organization");
    organization.resize(length - 1);
    const auto normalized = game_discovery::lower(organization);
    if (normalized.find(L"hypergryph") == normalized.npos && normalized.find(L"gryphline") == normalized.npos)
        throw std::runtime_error("Games.exe has a different trusted publisher: " + utf8(organization));
    return organization;
}

struct VerifiedFile {
    fs::path path;
    Handle file;
    std::wstring publisher;
    explicit VerifiedFile(const fs::path& candidate) {
        if (_wcsicmp(candidate.filename().c_str(), L"Games.exe") != 0)
            throw std::runtime_error("Official parent must be named Games.exe");
        path = fs::canonical(candidate);
        if (_wcsicmp(path.filename().c_str(), L"Games.exe") != 0)
            throw std::runtime_error("Official parent resolves to a different executable name");
        file = Handle(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!file.value) throw windows_error("Lock official launcher " + utf8(path.wstring()));
        publisher = verified_publisher(path, file.value);
    }
};

inline std::vector<std::uint32_t> version_number(const std::wstring& name) {
    std::vector<std::uint32_t> version;
    std::uint64_t part = 0;
    bool digit = false;
    for (wchar_t ch : name) {
        if (ch >= L'0' && ch <= L'9') {
            digit = true;
            part = part * 10 + (ch - L'0');
            if (part > std::numeric_limits<std::uint32_t>::max()) return {};
        } else if (ch == L'.' && digit && version.size() < 7) {
            version.push_back(static_cast<std::uint32_t>(part));
            part = 0;
            digit = false;
        } else return {};
    }
    if (!digit) return {};
    version.push_back(static_cast<std::uint32_t>(part));
    return version;
}

struct Candidate {
    fs::path path;
    std::vector<std::uint32_t> version;
};

inline std::vector<Candidate> candidates(const fs::path& root) {
    std::vector<Candidate> found;
    std::error_code error;
    if (fs::is_regular_file(root / L"Games.exe", error))
        found.push_back({root / L"Games.exe", version_number(root.filename().wstring())});
    fs::directory_iterator cursor(root, fs::directory_options::skip_permission_denied, error), end;
    for (std::size_t count = 0; !error && cursor != end && count < 512; ++count, cursor.increment(error)) {
        auto version = version_number(cursor->path().filename().wstring());
        if (version.empty()) continue;
        const auto executable = cursor->path() / L"Games.exe";
        std::error_code entry_error;
        if (fs::is_regular_file(executable, entry_error)) found.push_back({executable, std::move(version)});
    }
    std::sort(found.begin(), found.end(), [](const Candidate& left, const Candidate& right) {
        const auto length = (std::max)(left.version.size(), right.version.size());
        for (std::size_t index = 0; index < length; ++index) {
            const auto a = index < left.version.size() ? left.version[index] : 0;
            const auto b = index < right.version.size() ? right.version[index] : 0;
            if (a != b) return a > b;
        }
        return left.path.wstring() < right.path.wstring();
    });
    return found;
}

struct SuspendedProcess {
    PROCESS_INFORMATION process{};
    ~SuspendedProcess() {
        // This handle only comes from our own CREATE_SUSPENDED call. The primary
        // thread is never resumed, and no existing process is selected by PID.
        if (process.hProcess) {
            if (WaitForSingleObject(process.hProcess, 0) == WAIT_TIMEOUT) {
                TerminateProcess(process.hProcess, 0);
                WaitForSingleObject(process.hProcess, 2000);
            }
            CloseHandle(process.hProcess);
        }
        if (process.hThread) CloseHandle(process.hThread);
    }
    SuspendedProcess() = default;
    SuspendedProcess(const SuspendedProcess&) = delete;
    SuspendedProcess& operator=(const SuspendedProcess&) = delete;
};

class Attributes {
    std::vector<BYTE> storage;
    bool initialized = false;
public:
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
    explicit Attributes(HANDLE& parent) {
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        if (!bytes) throw windows_error("Size parent process attributes");
        storage.resize(bytes);
        list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &bytes))
            throw windows_error("Initialize parent process attributes");
        initialized = true;
        if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_PARENT_PROCESS, &parent,
                                        sizeof(parent), nullptr, nullptr)) {
            const DWORD code = GetLastError();
            DeleteProcThreadAttributeList(list);
            initialized = false;
            throw windows_error("Set official parent process", code);
        }
    }
    ~Attributes() { if (initialized) DeleteProcThreadAttributeList(list); }
    Attributes(const Attributes&) = delete;
    Attributes& operator=(const Attributes&) = delete;
};
}

// Read-only discovery. Prefer an official launcher beside the selected game,
// then the current user's or machine's installed launcher registry entries.
inline std::filesystem::path detect_official_launcher(const std::filesystem::path& game) {
    namespace fs = std::filesystem;
    std::vector<fs::path> roots;
    std::error_code error;
    fs::path ancestor = fs::absolute(game, error).parent_path();
    for (std::size_t depth = 0; !error && !ancestor.empty() && depth < 8; ++depth) {
        game_discovery::add_unique(roots, ancestor);
        const auto next = ancestor.parent_path();
        if (next == ancestor) break;
        ancestor = next;
    }
    for (const auto& root : game_discovery::registry_roots()) game_discovery::add_unique(roots, root);
    std::string diagnostics;
    for (const auto& root : roots) {
        for (const auto& candidate : official_launch::candidates(root)) {
            try {
                official_launch::VerifiedFile verified(candidate.path);
                return verified.path;
            } catch (const std::exception& failure) {
                if (!diagnostics.empty()) diagnostics += "\n";
                diagnostics += failure.what();
            }
        }
    }
    if (diagnostics.empty()) diagnostics = "No Games.exe was found in the game's ancestors or installed launcher directories.";
    throw std::runtime_error("Cannot find a trusted Hypergryph or GRYPHLINE launcher. " + diagnostics);
}

class OfficialParent {
    official_launch::VerifiedFile launcher_;
    official_launch::SuspendedProcess parent_;
public:
    explicit OfficialParent(const std::filesystem::path& launcher) : launcher_(launcher) {
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESHOWWINDOW;
        startup.wShowWindow = SW_HIDE;
        auto command = official_launch::quote(launcher_.path.wstring());
        if (!CreateProcessW(launcher_.path.c_str(), command.data(), nullptr, nullptr, FALSE,
                            CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, nullptr,
                            launcher_.path.parent_path().c_str(), &startup, &parent_.process))
            throw official_launch::windows_error("Create suspended official parent");
    }
    ~OfficialParent() = default;
    OfficialParent(const OfficialParent&) = delete;
    OfficialParent& operator=(const OfficialParent&) = delete;

    DWORD pid() const { return parent_.process.dwProcessId; }
    const std::filesystem::path& path() const { return launcher_.path; }
    const std::wstring& publisher() const { return launcher_.publisher; }

    // The caller owns the returned game handles. The game's primary thread runs
    // normally. Keep this OfficialParent alive through the game's bootstrap.
    PROCESS_INFORMATION create_game(const std::filesystem::path& game, std::wstring full_command_line,
                                    const std::filesystem::path& working_directory, bool suspended = false) const {
        if (WaitForSingleObject(parent_.process.hProcess, 0) != WAIT_TIMEOUT)
            throw std::runtime_error("The owned official parent is no longer available");
        HANDLE parent_handle = parent_.process.hProcess;
        official_launch::Attributes attributes(parent_handle);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.lpAttributeList = attributes.list;
        PROCESS_INFORMATION child{};
        if (!CreateProcessW(game.c_str(), full_command_line.data(), nullptr, nullptr, FALSE,
                            EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | (suspended ? CREATE_SUSPENDED : 0), nullptr,
                            working_directory.c_str(), &startup.StartupInfo, &child))
            throw official_launch::windows_error("Start game with official parent");
        return child;
    }
};
}
