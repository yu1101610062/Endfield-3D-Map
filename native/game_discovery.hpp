#pragma once
#include <windows.h>
#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <string>
#include <vector>

namespace endfield_map {
namespace game_discovery {
namespace fs = std::filesystem;

struct RegistryKey {
    HKEY value = nullptr;
    ~RegistryKey() { if (value) RegCloseKey(value); }
    RegistryKey() = default;
    RegistryKey(const RegistryKey&) = delete;
    RegistryKey& operator=(const RegistryKey&) = delete;
};

inline std::wstring lower(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) { return std::towlower(ch); });
    return value;
}

inline std::wstring read_string(HKEY key, const wchar_t* name) {
    DWORD kind = 0, bytes = 0;
    if (RegQueryValueExW(key, name, nullptr, &kind, nullptr, &bytes) != ERROR_SUCCESS ||
        (kind != REG_SZ && kind != REG_EXPAND_SZ) || bytes > 65536 || bytes % sizeof(wchar_t)) return {};
    std::wstring value(bytes / sizeof(wchar_t) + 1, L'\0');
    if (RegQueryValueExW(key, name, nullptr, &kind, reinterpret_cast<BYTE*>(value.data()), &bytes) != ERROR_SUCCESS)
        return {};
    value.resize(wcsnlen(value.data(), value.size()));
    if (kind == REG_EXPAND_SZ) {
        const DWORD length = ExpandEnvironmentStringsW(value.c_str(), nullptr, 0);
        if (!length || length > 32768) return {};
        std::wstring expanded(length, L'\0');
        const DWORD written = ExpandEnvironmentStringsW(value.c_str(), expanded.data(), length);
        if (!written || written > length) return {};
        expanded.resize(written - 1);
        return expanded;
    }
    return value;
}

template<class Visitor>
inline void each_subkey(HKEY key, REGSAM view, Visitor visitor) {
    for (DWORD index = 0; index < 4096; ++index) {
        wchar_t name[256]{};
        DWORD length = 256;
        const LSTATUS result = RegEnumKeyExW(key, index, name, &length, nullptr, nullptr, nullptr, nullptr);
        if (result == ERROR_NO_MORE_ITEMS) break;
        if (result != ERROR_SUCCESS) continue;
        RegistryKey child;
        if (RegOpenKeyExW(key, name, 0, KEY_READ | view, &child.value) == ERROR_SUCCESS) visitor(child.value);
    }
}

inline void add_unique(std::vector<fs::path>& paths, fs::path candidate) {
    candidate = candidate.lexically_normal();
    if (!candidate.is_absolute()) return;
    const auto normalized = lower(candidate.wstring());
    if (std::none_of(paths.begin(), paths.end(), [&](const fs::path& path) {
        return lower(path.wstring()) == normalized;
    })) paths.push_back(std::move(candidate));
}

inline void add_root(std::vector<fs::path>& paths, std::wstring text, bool icon = false) {
    if (text.empty()) return;
    if (text.front() == L'"') {
        const auto end = text.find(L'"', 1);
        if (end == std::wstring::npos) return;
        text = text.substr(1, end - 1);
    } else if (icon) {
        const auto comma = text.rfind(L',');
        if (comma != std::wstring::npos) text.resize(comma);
    }
    fs::path path(text);
    if (lower(path.extension().wstring()) == L".exe") path = path.parent_path();
    // Never search network locations or arbitrary current-directory fallbacks.
    const auto root = path.root_path().wstring();
    if (root.empty() || GetDriveTypeW(root.c_str()) != DRIVE_FIXED) return;
    add_unique(paths, std::move(path));
}

inline std::vector<fs::path> registry_roots() {
    std::vector<fs::path> roots;
    constexpr const wchar_t* launcher_keys[] = {L"Software\\Hypergryph\\Launcher", L"Software\\GRYPHLINE\\Launcher"};
    for (HKEY hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        for (REGSAM view : {KEY_WOW64_64KEY, KEY_WOW64_32KEY}) {
            for (const auto* name : launcher_keys) {
                RegistryKey key;
                if (RegOpenKeyExW(hive, name, 0, KEY_READ | view, &key.value) != ERROR_SUCCESS) continue;
                auto collect = [&](HKEY entry) {
                    for (const auto* field : {L"install_path", L"InstallPath", L"InstallLocation"})
                        add_root(roots, read_string(entry, field));
                };
                collect(key.value);
                each_subkey(key.value, view, collect);
            }
            RegistryKey uninstall;
            if (RegOpenKeyExW(hive, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
                              0, KEY_READ | view, &uninstall.value) != ERROR_SUCCESS) continue;
            each_subkey(uninstall.value, view, [&](HKEY entry) {
                const auto name = lower(read_string(entry, L"DisplayName"));
                if (name.find(L"hypergryph") == std::wstring::npos && name.find(L"gryphline") == std::wstring::npos &&
                    name.find(L"鹰角") == std::wstring::npos && name.find(L"终末地") == std::wstring::npos &&
                    name.find(L"endfield") == std::wstring::npos) return;
                add_root(roots, read_string(entry, L"InstallLocation"));
                add_root(roots, read_string(entry, L"DisplayIcon"), true);
            });
        }
    }
    return roots;
}

inline bool is_game_directory(const fs::path& directory) {
    std::error_code error;
    return fs::is_regular_file(directory / L"Endfield.exe", error) &&
        fs::is_directory(directory / L"Endfield_Data", error) &&
        fs::is_regular_file(directory / L"GameAssembly.dll", error);
}

inline void collect_games(const fs::path& root, std::vector<fs::path>& games) {
    const auto add = [&](const fs::path& directory) {
        if (is_game_directory(directory)) add_unique(games, directory / L"Endfield.exe");
    };
    add(root);
    add(root / L"games" / L"Endfield Game");
    add(root / L"Endfield Game");
    // Support renamed game folders under an official launcher's games directory.
    // This is deliberately one level, with no drive-wide search.
    std::error_code error;
    fs::directory_iterator cursor(root / L"games", fs::directory_options::skip_permission_denied, error), end;
    std::vector<fs::path> children;
    for (size_t count = 0; !error && cursor != end && count < 128; ++count, cursor.increment(error))
        children.push_back(cursor->path());
    std::sort(children.begin(), children.end());
    for (const auto& child : children) add(child);
}
} // namespace game_discovery

inline std::vector<std::filesystem::path> installed_games() {
    std::vector<std::filesystem::path> games;
    for (const auto& root : game_discovery::registry_roots()) game_discovery::collect_games(root, games);
    return games;
}

inline std::filesystem::path detect_installed_game() {
    const auto games = installed_games();
    return games.empty() ? std::filesystem::path{} : games.front();
}
} // namespace endfield_map
