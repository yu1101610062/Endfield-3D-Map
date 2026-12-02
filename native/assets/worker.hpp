#pragma once
#include <cstdint>
#include <span>
#include <string>
namespace endfield_map::assets {
int worker_main(std::span<const std::wstring> arguments) noexcept;
int run_worker(std::uintptr_t mapping, std::uintptr_t command, std::uintptr_t response,
               std::uintptr_t parent);
} // namespace endfield_map::assets
