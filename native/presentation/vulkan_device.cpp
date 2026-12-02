#include "vulkan_device.hpp"
#include <cstring>

namespace endfield_map::presentation::vk {
void Device::load() {
#define LOAD(name) name = reinterpret_cast<PFN_##name>(device_proc(handle, #name));
    MAP_VK_DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    instance->memory(physical, &memory);
    instance->properties(physical, &properties);
    unsigned count = 0;
    instance->queues(physical, &count, nullptr);
    families.resize(count);
    instance->queues(physical, &count, families.data());
}
unsigned Device::memory_type(unsigned bits, VkMemoryPropertyFlags flags) const {
    for (unsigned i = 0; i < memory.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & flags) == flags)
            return i;
    throw std::runtime_error("No compatible Vulkan map memory");
}
Buffer::Buffer(Device &d, VkDeviceSize bytes, VkBufferUsageFlags usage, VkMemoryPropertyFlags flags)
    : device(&d), size(bytes) {
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = bytes;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    check(d.vkCreateBuffer(d.handle, &info, nullptr, &handle));
    try {
        VkMemoryRequirements requirements{};
        d.vkGetBufferMemoryRequirements(d.handle, handle, &requirements);
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = d.memory_type(requirements.memoryTypeBits, flags);
        check(d.vkAllocateMemory(d.handle, &allocation, nullptr, &memory));
        check(d.vkBindBufferMemory(d.handle, handle, memory, 0));
    } catch (...) {
        if (memory)
            d.vkFreeMemory(d.handle, memory, nullptr);
        d.vkDestroyBuffer(d.handle, handle, nullptr);
        throw;
    }
}
Buffer::~Buffer() {
    if (handle)
        device->vkDestroyBuffer(device->handle, handle, nullptr);
    if (memory)
        device->vkFreeMemory(device->handle, memory, nullptr);
}
void Buffer::write(const void *source, size_t bytes) {
    if (bytes > size)
        throw std::runtime_error("Vulkan upload exceeds buffer");
    void *p = nullptr;
    check(device->vkMapMemory(device->handle, memory, 0, VK_WHOLE_SIZE, 0, &p));
    std::memcpy(p, source, bytes);
    device->vkUnmapMemory(device->handle, memory);
}
void Buffer::read(void *target, size_t bytes) {
    if (bytes > size)
        throw std::runtime_error("Vulkan readback exceeds buffer");
    void *p = nullptr;
    check(device->vkMapMemory(device->handle, memory, 0, VK_WHOLE_SIZE, 0, &p));
    std::memcpy(target, p, bytes);
    device->vkUnmapMemory(device->handle, memory);
}
Image::Image(Device &d, unsigned w, unsigned h, VkFormat format, VkImageUsageFlags usage,
             VkImageAspectFlags aspect, VkSampleCountFlagBits samples)
    : device(&d) {
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {w, h, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = samples;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    check(d.vkCreateImage(d.handle, &info, nullptr, &handle));
    try {
        VkMemoryRequirements requirements;
        d.vkGetImageMemoryRequirements(d.handle, handle, &requirements);
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex =
            d.memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        check(d.vkAllocateMemory(d.handle, &allocation, nullptr, &memory));
        check(d.vkBindImageMemory(d.handle, handle, memory, 0));
        VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        v.image = handle;
        v.viewType = VK_IMAGE_VIEW_TYPE_2D;
        v.format = format;
        v.subresourceRange = {aspect, 0, 1, 0, 1};
        check(d.vkCreateImageView(d.handle, &v, nullptr, &view));
    } catch (...) {
        if (view)
            d.vkDestroyImageView(d.handle, view, nullptr);
        d.vkDestroyImage(d.handle, handle, nullptr);
        if (memory)
            d.vkFreeMemory(d.handle, memory, nullptr);
        throw;
    }
}
Image::~Image() {
    if (view)
        device->vkDestroyImageView(device->handle, view, nullptr);
    if (handle)
        device->vkDestroyImage(device->handle, handle, nullptr);
    if (memory)
        device->vkFreeMemory(device->handle, memory, nullptr);
}
void barrier(Device &d, VkCommandBuffer command, VkImage image, VkImageLayout before, VkImageLayout after,
             VkAccessFlags read, VkAccessFlags write, VkPipelineStageFlags source,
             VkPipelineStageFlags dest) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = read;
    b.dstAccessMask = write;
    b.oldLayout = before;
    b.newLayout = after;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    d.vkCmdPipelineBarrier(command, source, dest, 0, 0, nullptr, 0, nullptr, 1, &b);
}
} // namespace endfield_map::presentation::vk
