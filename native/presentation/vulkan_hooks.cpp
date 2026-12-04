#include "vulkan_device.hpp"
#include "graphics.hpp"
#include "state.hpp"
#include "navigation/gpu_collision.hpp"
#include "MinHook.h"
#include <cstring>

namespace endfield_map::presentation::vk {
PFN_vkGetInstanceProcAddr instance_proc = nullptr;
PFN_vkGetDeviceProcAddr device_proc = nullptr;
namespace {
PFN_vkCreateInstance original_create_instance = nullptr;
PFN_vkCreateDevice export_create_device = nullptr;
PFN_vkQueuePresentKHR export_present = nullptr;
std::mutex records_lock, draw_lock;
std::map<VkInstance, std::shared_ptr<Instance>> instances;
std::map<VkPhysicalDevice, std::shared_ptr<Instance>> physicals;
std::map<VkDevice, std::shared_ptr<Device>> devices;
std::map<VkQueue, Queue> queues;
std::map<VkSurfaceKHR, HWND> windows;
std::map<VkSwapchainKHR, std::shared_ptr<Swap>> swaps;
std::shared_ptr<Instance> instance(VkInstance key) {
    std::lock_guard lock(records_lock);
    auto it = instances.find(key);
    return it == instances.end() ? nullptr : it->second;
}
std::shared_ptr<Device> device(VkDevice key) {
    std::lock_guard lock(records_lock);
    auto it = devices.find(key);
    return it == devices.end() ? nullptr : it->second;
}
template <class T> T instance_fn(VkInstance handle, const char *name) {
    return reinterpret_cast<T>(instance_proc(handle, name));
}
VKAPI_ATTR VkResult VKAPI_CALL create_instance(const VkInstanceCreateInfo *info,
                                               const VkAllocationCallbacks *allocator, VkInstance *result) {
    auto status = original_create_instance(info, allocator, result);
    if (status == VK_SUCCESS)
        try {
            auto i = std::make_shared<Instance>();
            i->handle = *result;
            i->api = info->pApplicationInfo ? info->pApplicationInfo->apiVersion : VK_API_VERSION_1_0;
            if (!i->api)
                i->api = VK_API_VERSION_1_0;
            i->memory = instance_fn<PFN_vkGetPhysicalDeviceMemoryProperties>(
                *result, "vkGetPhysicalDeviceMemoryProperties");
            i->properties =
                instance_fn<PFN_vkGetPhysicalDeviceProperties>(*result, "vkGetPhysicalDeviceProperties");
            i->queues = instance_fn<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
                *result, "vkGetPhysicalDeviceQueueFamilyProperties");
            i->surface_caps = instance_fn<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(
                *result, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
            std::lock_guard lock(records_lock);
            instances[*result] = i;
        } catch (const std::exception &e) {
            state().fail(e.what());
        }
    return status;
}
VKAPI_ATTR VkResult VKAPI_CALL enumerate_physical(VkInstance handle, unsigned *count,
                                                  VkPhysicalDevice *results) {
    auto fn = instance_fn<PFN_vkEnumeratePhysicalDevices>(handle, "vkEnumeratePhysicalDevices");
    auto status = fn(handle, count, results);
    if (results && (status == VK_SUCCESS || status == VK_INCOMPLETE)) {
        auto i = instance(handle);
        std::lock_guard lock(records_lock);
        for (unsigned n = 0; n < *count; ++n)
            physicals[results[n]] = i;
    }
    return status;
}
VKAPI_ATTR VkResult VKAPI_CALL enumerate_groups(VkInstance handle, unsigned *count,
                                                VkPhysicalDeviceGroupProperties *results) {
    auto fn = instance_fn<PFN_vkEnumeratePhysicalDeviceGroups>(handle, "vkEnumeratePhysicalDeviceGroups");
    if (!fn)
        fn = instance_fn<PFN_vkEnumeratePhysicalDeviceGroups>(handle, "vkEnumeratePhysicalDeviceGroupsKHR");
    auto status = fn(handle, count, results);
    if (results && (status == VK_SUCCESS || status == VK_INCOMPLETE)) {
        auto i = instance(handle);
        std::lock_guard lock(records_lock);
        for (unsigned n = 0; n < *count; ++n)
            for (unsigned j = 0; j < results[n].physicalDeviceCount; ++j)
                physicals[results[n].physicalDevices[j]] = i;
    }
    return status;
}
VKAPI_ATTR VkResult VKAPI_CALL create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo *info,
                                             const VkAllocationCallbacks *allocator, VkDevice *result) {
    std::shared_ptr<Instance> i;
    {
        std::lock_guard lock(records_lock);
        auto found = physicals.find(physical);
        if (found != physicals.end())
            i = found->second;
        if (!i && instances.size() == 1)
            i = instances.begin()->second;
    }
    auto fn = i ? instance_fn<PFN_vkCreateDevice>(i->handle, "vkCreateDevice") : export_create_device;
    auto status = fn(physical, info, allocator, result);
    if (status == VK_SUCCESS && i)
        try {
            auto d = std::make_shared<Device>();
            d->handle = *result;
            d->physical = physical;
            d->instance = i;
            d->load();
            std::lock_guard lock(records_lock);
            devices[*result] = d;
        } catch (const std::exception &e) {
            state().fail(e.what());
        }
    return status;
}
VKAPI_ATTR void VKAPI_CALL get_queue(VkDevice handle, unsigned family, unsigned index, VkQueue *result) {
    auto fn = reinterpret_cast<PFN_vkGetDeviceQueue>(device_proc(handle, "vkGetDeviceQueue"));
    fn(handle, family, index, result);
    if (auto d = device(handle)) {
        std::lock_guard lock(records_lock);
        queues[*result] = {*result, d, family};
    }
}
VKAPI_ATTR void VKAPI_CALL get_queue2(VkDevice handle, const VkDeviceQueueInfo2 *info, VkQueue *result) {
    auto fn = reinterpret_cast<PFN_vkGetDeviceQueue2>(device_proc(handle, "vkGetDeviceQueue2"));
    fn(handle, info, result);
    if (auto d = device(handle)) {
        std::lock_guard lock(records_lock);
        queues[*result] = {*result, d, info->queueFamilyIndex};
    }
}
VKAPI_ATTR VkResult VKAPI_CALL create_surface(VkInstance handle, const VkWin32SurfaceCreateInfoKHR *info,
                                              const VkAllocationCallbacks *allocator, VkSurfaceKHR *result) {
    auto status = instance_fn<PFN_vkCreateWin32SurfaceKHR>(handle, "vkCreateWin32SurfaceKHR")(
        handle, info, allocator, result);
    if (status == VK_SUCCESS) {
        std::lock_guard lock(records_lock);
        windows[*result] = info->hwnd;
    }
    return status;
}
VKAPI_ATTR void VKAPI_CALL destroy_surface(VkInstance handle, VkSurfaceKHR surface,
                                           const VkAllocationCallbacks *allocator) {
    {
        std::lock_guard lock(records_lock);
        windows.erase(surface);
    }
    instance_fn<PFN_vkDestroySurfaceKHR>(handle, "vkDestroySurfaceKHR")(handle, surface, allocator);
}
VKAPI_ATTR VkResult VKAPI_CALL create_swapchain(VkDevice handle, const VkSwapchainCreateInfoKHR *info,
                                                const VkAllocationCallbacks *allocator,
                                                VkSwapchainKHR *result) {
    auto d = device(handle);
    auto copy = *info;
    HWND window = nullptr;
    {
        std::lock_guard lock(records_lock);
        auto it = windows.find(info->surface);
        if (it != windows.end())
            window = it->second;
    }
    bool usable = false;
    if (d && window && d->instance->surface_caps) {
        VkSurfaceCapabilitiesKHR capabilities{};
        if (d->instance->surface_caps(d->physical, info->surface, &capabilities) == VK_SUCCESS &&
            (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) &&
            (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
            copy.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            usable = info->imageArrayLayers == 1;
        }
    }
    auto fn = reinterpret_cast<PFN_vkCreateSwapchainKHR>(device_proc(handle, "vkCreateSwapchainKHR"));
    auto status = fn(handle, &copy, allocator, result);
    if (status == VK_SUCCESS && d)
        try {
            auto swap = std::make_shared<Swap>();
            swap->handle = *result;
            swap->device = d;
            swap->window = window;
            swap->format = info->imageFormat;
            swap->space = info->imageColorSpace;
            swap->extent = info->imageExtent;
            swap->sharing = info->imageSharingMode;
            swap->usable = usable;
            if (info->queueFamilyIndexCount)
                swap->sharing_families.assign(info->pQueueFamilyIndices,
                                              info->pQueueFamilyIndices + info->queueFamilyIndexCount);
            unsigned count = 0;
            check(d->vkGetSwapchainImagesKHR(handle, *result, &count, nullptr));
            swap->images.resize(count);
            check(d->vkGetSwapchainImagesKHR(handle, *result, &count, swap->images.data()));
            swap->usable &= count >= 2;
            std::lock_guard lock(records_lock);
            swaps[*result] = swap;
        } catch (const std::exception &e) {
            state().fail(e.what());
        }
    return status;
}
VKAPI_ATTR void VKAPI_CALL destroy_swapchain(VkDevice handle, VkSwapchainKHR swap,
                                             const VkAllocationCallbacks *allocator) {
    {
        std::lock_guard drawing(draw_lock);
        std::shared_ptr<Swap> old;
        {
            std::lock_guard lock(records_lock);
            auto it = swaps.find(swap);
            if (it != swaps.end()) {
                old = std::move(it->second);
                swaps.erase(it);
            }
        }
        if (old)
            old->renderer.reset();
    }
    reinterpret_cast<PFN_vkDestroySwapchainKHR>(device_proc(handle, "vkDestroySwapchainKHR"))(handle, swap,
                                                                                              allocator);
}
VKAPI_ATTR void VKAPI_CALL destroy_device(VkDevice handle, const VkAllocationCallbacks *allocator) {
    {
        std::lock_guard drawing(draw_lock);
        std::lock_guard lock(records_lock);
        for (auto it = swaps.begin(); it != swaps.end();)
            if (it->second->device->handle == handle)
                it = swaps.erase(it);
            else
                ++it;
        for (auto it = queues.begin(); it != queues.end();)
            if (it->second.device->handle == handle)
                it = queues.erase(it);
            else
                ++it;
        devices.erase(handle);
    }
    reinterpret_cast<PFN_vkDestroyDevice>(device_proc(handle, "vkDestroyDevice"))(handle, allocator);
}
VKAPI_ATTR void VKAPI_CALL destroy_instance(VkInstance handle, const VkAllocationCallbacks *allocator) {
    {
        std::lock_guard lock(records_lock);
        instances.erase(handle);
        for (auto it = physicals.begin(); it != physicals.end();)
            if (it->second && it->second->handle == handle)
                it = physicals.erase(it);
            else
                ++it;
    }
    instance_fn<PFN_vkDestroyInstance>(handle, "vkDestroyInstance")(handle, allocator);
}
VKAPI_ATTR VkResult VKAPI_CALL present(VkQueue handle, const VkPresentInfoKHR *info) {
    Queue queue;
    std::shared_ptr<Swap> swap;
    unsigned index = 0;
    {
        std::lock_guard lock(records_lock);
        auto found = queues.find(handle);
        if (found != queues.end())
            queue = found->second;
        for (unsigned i = 0; i < info->swapchainCount; ++i) {
            auto it = swaps.find(info->pSwapchains[i]);
            if (it != swaps.end() && it->second->usable && it->second->extent.width >= 320) {
                swap = it->second;
                index = i;
                break;
            }
        }
    }
    auto fn = queue.device ? queue.device->vkQueuePresentKHR : export_present;
    VkPresentInfoKHR next = *info;
    VkSemaphore finished = nullptr;
    if (queue.device && swap && queue.device == swap->device &&
        queue.family < queue.device->families.size() &&
        (queue.device->families[queue.family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
        state().seen_frames.fetch_add(1);
        std::unique_lock lock(draw_lock, std::try_to_lock);
        if (!lock.owns_lock())
            state().contended_frames.fetch_add(1);
        if (lock.owns_lock())
            try {
                if (!state().enabled)
                    swap->renderer.reset();
                else {
                    if (!swap->renderer)
                        swap->renderer = create_renderer(*swap, queue);
                    auto ready = render(*swap->renderer, info->pImageIndices[index],
                                        {info->pWaitSemaphores, info->waitSemaphoreCount});
                    if (ready) {
                        finished = *ready;
                        next.waitSemaphoreCount = 1;
                        next.pWaitSemaphores = &finished;
                    }
                }
            } catch (const std::exception &e) {
                state().fail(e.what());
                swap->usable = false;
                swap->renderer.reset();
            }
    }
    return fn(handle, &next);
}
PFN_vkVoidFunction wrapper(const char *name) {
#define MATCH(vkname, fn)                                                                                    \
    if (std::strcmp(name, #vkname) == 0)                                                                     \
    return reinterpret_cast<PFN_vkVoidFunction>(&fn)
    MATCH(vkCreateInstance, create_instance);
    MATCH(vkEnumeratePhysicalDevices, enumerate_physical);
    MATCH(vkEnumeratePhysicalDeviceGroups, enumerate_groups);
    MATCH(vkEnumeratePhysicalDeviceGroupsKHR, enumerate_groups);
    MATCH(vkCreateDevice, create_device);
    MATCH(vkDestroyDevice, destroy_device);
    MATCH(vkDestroyInstance, destroy_instance);
    MATCH(vkGetDeviceQueue, get_queue);
    MATCH(vkGetDeviceQueue2, get_queue2);
    MATCH(vkCreateWin32SurfaceKHR, create_surface);
    MATCH(vkDestroySurfaceKHR, destroy_surface);
    MATCH(vkCreateSwapchainKHR, create_swapchain);
    MATCH(vkDestroySwapchainKHR, destroy_swapchain);
    MATCH(vkQueuePresentKHR, present);
#undef MATCH
    return nullptr;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL get_device_proc(VkDevice handle, const char *name) {
    auto original = device_proc(handle, name);
    if (!original)
        return nullptr;
    if (auto fn = wrapper(name))
        return fn;
    return original;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL get_instance_proc(VkInstance handle, const char *name) {
    auto original = instance_proc(handle, name);
    if (!original)
        return nullptr;
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&get_device_proc);
    if (std::strcmp(name, "vkGetInstanceProcAddr") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(&get_instance_proc);
    if (auto fn = wrapper(name))
        return fn;
    return original;
}
} // namespace
bool install() {
    HMODULE module = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module)
        return false;
    export_create_device = reinterpret_cast<PFN_vkCreateDevice>(GetProcAddress(module, "vkCreateDevice"));
    export_present = reinterpret_cast<PFN_vkQueuePresentKHR>(GetProcAddress(module, "vkQueuePresentKHR"));
    if (!export_create_device || !export_present)
        return false;
    auto patch = [&](const char *name, void *callback, void **original) {
        auto fn = GetProcAddress(module, name);
        return fn && MH_CreateHook(reinterpret_cast<void *>(fn), callback, original) == MH_OK &&
               MH_EnableHook(reinterpret_cast<void *>(fn)) == MH_OK;
    };
    if (!patch("vkGetInstanceProcAddr", reinterpret_cast<void *>(&get_instance_proc),
               reinterpret_cast<void **>(&instance_proc)))
        return false;
    if (!patch("vkGetDeviceProcAddr", reinterpret_cast<void *>(&get_device_proc),
               reinterpret_cast<void **>(&device_proc)))
        return false;
    const bool installed = patch("vkCreateInstance", reinterpret_cast<void *>(&create_instance),
                                 reinterpret_cast<void **>(&original_create_instance));
    if (installed)
        navigation::set_gpu_vulkan_loader(reinterpret_cast<void *>(instance_proc),
                                         reinterpret_cast<void *>(device_proc),
                                         reinterpret_cast<void *>(original_create_instance));
    return installed;
}
} // namespace endfield_map::presentation::vk
namespace endfield_map::presentation {
bool install_vulkan() {
    return vk::install();
}
} // namespace endfield_map::presentation
