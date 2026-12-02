#pragma once
#include "win32_raii.hpp"
#include <vulkan/vulkan.h>
#include <map>
#include <memory>
#include <mutex>
#include <functional>
#include <optional>
#include <span>

namespace endfield_map::presentation::vk {
inline void check(VkResult r) {
    if (r != VK_SUCCESS)
        throw std::runtime_error("Vulkan map rendering failed: " + std::to_string(r));
}
extern PFN_vkGetInstanceProcAddr instance_proc;
extern PFN_vkGetDeviceProcAddr device_proc;
#define MAP_VK_DEVICE_FUNCTIONS(X)                                                                           \
    X(vkGetDeviceQueue)                                                                                      \
    X(vkGetDeviceQueue2) X(vkGetSwapchainImagesKHR) X(vkQueuePresentKHR) X(vkQueueSubmit) X(                 \
        vkQueueWaitIdle) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkDestroyDevice)                 \
        X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(           \
            vkCreateImageView) X(vkDestroyImageView) X(vkCreateBuffer) X(vkDestroyBuffer)                    \
            X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkAllocateMemory) X(vkFreeMemory) X(    \
                vkMapMemory) X(vkUnmapMemory) X(vkFlushMappedMemoryRanges) X(vkInvalidateMappedMemoryRanges) \
                X(vkCreateSampler) X(vkDestroySampler) X(vkCreateDescriptorPool) X(                          \
                    vkDestroyDescriptorPool) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout)  \
                    X(vkAllocateDescriptorSets) X(vkFreeDescriptorSets) X(vkUpdateDescriptorSets) X(         \
                        vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateShaderModule)           \
                        X(vkDestroyShaderModule) X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) X(        \
                            vkCreateRenderPass) X(vkDestroyRenderPass) X(vkCreateFramebuffer)                \
                            X(vkDestroyFramebuffer) X(vkCreateCommandPool) X(vkDestroyCommandPool) X(        \
                                vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer)      \
                                X(vkResetCommandPool) X(vkCreateFence) X(vkDestroyFence) X(vkGetFenceStatus) \
                                    X(vkResetFences) X(vkWaitForFences) X(vkCreateSemaphore)                 \
                                        X(vkDestroySemaphore) X(vkCmdPipelineBarrier) X(vkCmdCopyImage)      \
                                            X(vkCmdCopyBuffer) X(vkCmdCopyBufferToImage)                     \
                                                X(vkCmdCopyImageToBuffer) X(vkCmdBeginRenderPass)            \
                                                    X(vkCmdEndRenderPass) X(vkCmdBindPipeline) X(            \
                                                        vkCmdSetViewport) X(vkCmdSetScissor)                 \
                                                        X(vkCmdBindVertexBuffers) X(vkCmdBindDescriptorSets) \
                                                            X(vkCmdPushConstants) X(vkCmdDraw)               \
                                                                X(vkCreateQueryPool) X(vkDestroyQueryPool)   \
                                                                    X(vkGetQueryPoolResults)                 \
                                                                        X(vkCmdResetQueryPool)               \
                                                                            X(vkCmdWriteTimestamp)
struct Instance {
    VkInstance handle = nullptr;
    unsigned api = VK_API_VERSION_1_0;
    PFN_vkGetPhysicalDeviceMemoryProperties memory = nullptr;
    PFN_vkGetPhysicalDeviceProperties properties = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties queues = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR surface_caps = nullptr;
};
struct Device {
    VkDevice handle = nullptr;
    VkPhysicalDevice physical = nullptr;
    std::shared_ptr<Instance> instance;
    VkPhysicalDeviceMemoryProperties memory{};
    VkPhysicalDeviceProperties properties{};
    std::vector<VkQueueFamilyProperties> families;
#define DECLARE(name) PFN_##name name = nullptr;
    MAP_VK_DEVICE_FUNCTIONS(DECLARE)
#undef DECLARE
    void load();
    unsigned memory_type(unsigned bits, VkMemoryPropertyFlags flags) const;
};
struct Queue {
    VkQueue handle = nullptr;
    std::shared_ptr<Device> device;
    unsigned family = 0;
};
struct Buffer {
    Device *device = nullptr;
    VkBuffer handle = nullptr;
    VkDeviceMemory memory = nullptr;
    VkDeviceSize size = 0;
    Buffer(Device &, VkDeviceSize, VkBufferUsageFlags, VkMemoryPropertyFlags);
    ~Buffer();
    void write(const void *, size_t);
    void read(void *, size_t);
};
struct Image {
    Device *device = nullptr;
    VkImage handle = nullptr;
    VkDeviceMemory memory = nullptr;
    VkImageView view = nullptr;
    Image(Device &, unsigned, unsigned, VkFormat, VkImageUsageFlags, VkImageAspectFlags,
          VkSampleCountFlagBits = VK_SAMPLE_COUNT_1_BIT);
    ~Image();
};
void barrier(Device &, VkCommandBuffer, VkImage, VkImageLayout, VkImageLayout, VkAccessFlags, VkAccessFlags,
             VkPipelineStageFlags, VkPipelineStageFlags);
class SwapRenderer;
struct Swap {
    VkSwapchainKHR handle = nullptr;
    std::shared_ptr<Device> device;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkExtent2D extent{};
    HWND window = nullptr;
    bool usable = false;
    VkSharingMode sharing = VK_SHARING_MODE_EXCLUSIVE;
    std::vector<unsigned> sharing_families;
    std::vector<VkImage> images;
    std::shared_ptr<SwapRenderer> renderer;
};
std::shared_ptr<SwapRenderer> create_renderer(Swap &, const Queue &);
std::optional<VkSemaphore> render(SwapRenderer &, unsigned image_index, std::span<const VkSemaphore> waits);
} // namespace endfield_map::presentation::vk
