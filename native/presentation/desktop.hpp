#pragma once
#include "win32_raii.hpp"
#include <span>
#include <stop_token>

namespace endfield_map::display {
struct Shared;
}
namespace endfield_map::presentation {
int display_main(std::span<const std::wstring>) noexcept;
void synchronize(std::stop_token, display::Shared &);
void write_navigation_diagnostics(DWORD game_pid) noexcept;
} // namespace endfield_map::presentation
