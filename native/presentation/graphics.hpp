#pragma once
#include "win32_raii.hpp"
namespace endfield_map::presentation {
bool install_graphics();
bool install_dx11();
bool install_vulkan();
void maintain_graphics();
} // namespace endfield_map::presentation
