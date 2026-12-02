#include "graphics.hpp"
#include "state.hpp"
#include "MinHook.h"
namespace endfield_map::presentation {
bool install_graphics() {
    auto initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED)
        return false;
    bool dx = install_dx11(), vk = install_vulkan();
    if (!dx && !vk) {
        state().fail(std::string("Graphics bootstrap: DX11=") + (dx ? "ready" : "unavailable") +
                     ", Vulkan=" + (vk ? "ready" : "unavailable"));
    }
    return dx || vk;
}
void maintain_graphics() {}
} // namespace endfield_map::presentation
