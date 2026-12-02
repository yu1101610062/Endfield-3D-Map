#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace endfield_map::launcher_graphics {
enum class Backend { vulkan, dx11 };

inline const wchar_t *name(Backend backend) {
    return backend == Backend::dx11 ? L"DX11" : L"Vulkan";
}
inline std::vector<std::wstring> arguments(Backend backend) {
    return {backend == Backend::dx11 ? L"-force-d3d11" : L"-force-vulkan"};
}
inline std::filesystem::path settings_path() {
    wchar_t directory[32768]{};
    const auto length = GetEnvironmentVariableW(L"LOCALAPPDATA", directory, 32768);
    if (!length || length >= 32768)
        throw std::runtime_error("Cannot locate local launcher settings");
    return std::filesystem::path(directory) / L"Endfield3DMap" / L"launcher.ini";
}
inline Backend load(const std::filesystem::path &file) {
    wchar_t value[32]{};
    GetPrivateProfileStringW(L"graphics", L"backend", L"vulkan", value, 32, file.c_str());
    return _wcsicmp(value, L"dx11") == 0 ? Backend::dx11 : Backend::vulkan;
}
inline Backend load() noexcept {
    try {
        return load(settings_path());
    } catch (...) {
        return Backend::vulkan;
    }
}
inline void save(const std::filesystem::path &file, Backend backend) {
    std::filesystem::create_directories(file.parent_path());
    if (!WritePrivateProfileStringW(L"graphics", L"backend", backend == Backend::dx11 ? L"dx11" : L"vulkan",
                                    file.c_str()))
        throw std::runtime_error("Cannot save launcher graphics preference (Windows " +
                                 std::to_string(GetLastError()) + ")");
}
inline void save(Backend backend) {
    save(settings_path(), backend);
}
} // namespace endfield_map::launcher_graphics
