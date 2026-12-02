#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <utility>
#include <stdexcept>
#include <string>
#include <filesystem>
#include <vector>
namespace endfield_map::win32 {
inline void check(bool success, const char *operation) {
    if (!success)
        throw std::runtime_error(std::string(operation) + " (Windows " + std::to_string(GetLastError()) +
                                 ")");
}
struct Handle {
    HANDLE h = nullptr;
    Handle() = default;
    explicit Handle(HANDLE p) : h(p == INVALID_HANDLE_VALUE ? nullptr : p) {}
    ~Handle() {
        reset();
    }
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
    Handle(Handle &&other) noexcept : h(std::exchange(other.h, nullptr)) {}
    Handle &operator=(Handle &&other) noexcept {
        if (this != &other) {
            reset();
            h = std::exchange(other.h, nullptr);
        }
        return *this;
    }
    void reset() {
        if (h)
            CloseHandle(std::exchange(h, nullptr));
    }
};
struct Mapping {
    void *p = nullptr;
    ~Mapping() {
        if (p)
            UnmapViewOfFile(p);
    }
    Mapping() = default;
    Mapping(const Mapping &) = delete;
    Mapping &operator=(const Mapping &) = delete;
};
inline std::filesystem::path module_path(HMODULE module) {
    std::wstring path(32768, 0);
    auto n = GetModuleFileNameW(module, path.data(), DWORD(path.size()));
    check(n && n < path.size(), "Read module path");
    path.resize(n);
    return path;
}
inline std::filesystem::path self_path() {
    HMODULE module = nullptr;
    check(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                 GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             reinterpret_cast<LPCWSTR>(&self_path), &module),
          "Read runtime module");
    return module_path(module);
}
class Attributes {
    std::vector<std::byte> storage;

  public:
    LPPROC_THREAD_ATTRIBUTE_LIST data = nullptr;
    explicit Attributes(DWORD count) {
        SIZE_T n = 0;
        InitializeProcThreadAttributeList(nullptr, count, 0, &n);
        storage.resize(n);
        data = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        check(InitializeProcThreadAttributeList(data, count, 0, &n), "Prepare process attributes");
    }
    ~Attributes() {
        DeleteProcThreadAttributeList(data);
    }
    void set(DWORD_PTR attribute, void *value, SIZE_T size) {
        check(UpdateProcThreadAttribute(data, 0, attribute, value, size, nullptr, nullptr),
              "Set process attribute");
    }
};
} // namespace endfield_map::win32
