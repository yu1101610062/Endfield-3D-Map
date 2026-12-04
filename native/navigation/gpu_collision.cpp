#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "gpu_collision.hpp"
#include "collision_comp.hpp"
#include <chrono>
#include <thread>
#include <cstring>
#include <atomic>
namespace endfield_map::navigation {
namespace {
std::atomic<void *> original_instance{nullptr}, original_device{nullptr}, original_create{nullptr};
void check(VkResult r) {
    if (r != VK_SUCCESS)
        throw std::runtime_error("Navigation Vulkan: " + std::to_string(r));
}
using Clock = std::chrono::steady_clock;
double ms(Clock::time_point t) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}
#define GPU_FUNCTIONS(X)                                                                                     \
    X(vkDestroyDevice)                                                                                       \
    X(vkGetDeviceQueue)                                                                                      \
    X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory)                \
        X(vkFreeMemory) X(vkBindBufferMemory) X(vkMapMemory) X(vkUnmapMemory) X(vkCreateCommandPool) X(      \
            vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkResetCommandPool) X(vkBeginCommandBuffer)  \
            X(vkEndCommandBuffer) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkCreateFence) X(vkDestroyFence)     \
                X(vkResetFences) X(vkWaitForFences) X(vkCmdCopyBuffer) X(vkCmdPipelineBarrier)               \
                    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreateDescriptorPool) \
                        X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets)     \
                            X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateShaderModule)     \
                                X(vkDestroyShaderModule) X(vkCreateComputePipelines) X(vkDestroyPipeline)    \
                                    X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants)    \
                                        X(vkCmdDispatch) X(vkCreateQueryPool) X(vkDestroyQueryPool)          \
                                            X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp)                    \
                                                X(vkGetQueryPoolResults)
} // namespace
void set_gpu_vulkan_loader(void *instance_proc, void *device_proc, void *create_instance) {
    original_device.store(device_proc);
    original_create.store(create_instance);
    original_instance.store(instance_proc);
}
struct GpuCollision::Impl {
    HMODULE loader = nullptr;
    VkInstance instance = nullptr;
    VkDevice device = nullptr;
    VkQueue queue = nullptr;
    PFN_vkDestroyInstance destroy_instance = nullptr;
#define DECLARE(name) PFN_##name name = nullptr;
    GPU_FUNCTIONS(DECLARE)
#undef DECLARE
    VkPhysicalDeviceMemoryProperties memory{};
    VkPhysicalDeviceProperties properties{};
    VkCommandPool pool = nullptr;
    VkCommandBuffer cmd = nullptr;
    VkFence fence = nullptr;
    VkDescriptorSetLayout set_layout = nullptr;
    VkDescriptorPool descriptor_pool = nullptr;
    VkDescriptorSet set = nullptr;
    VkPipelineLayout layout = nullptr;
    VkPipeline pipeline = nullptr;
    VkShaderModule shader = nullptr;
    VkQueryPool timestamps = nullptr;
    std::uint64_t timestamp_mask = ~std::uint64_t{0};
    struct Buffer {
        VkBuffer buffer = nullptr;
        VkDeviceMemory memory = nullptr;
        void *mapped = nullptr;
        VkDeviceSize size = 0;
    };
    Buffer nodes, triangles, rays, results, staging;
    GpuCollisionStats metrics;
    unsigned node_count = 0, batch_size = 8192;
    static constexpr unsigned capacity = 65536;
    ~Impl() {
        if (queue && vkQueueWaitIdle)
            vkQueueWaitIdle(queue);
        for (auto *b : {&nodes, &triangles, &rays, &results, &staging})
            release(*b);
        if (pipeline)
            vkDestroyPipeline(device, pipeline, nullptr);
        if (shader)
            vkDestroyShaderModule(device, shader, nullptr);
        if (layout)
            vkDestroyPipelineLayout(device, layout, nullptr);
        if (descriptor_pool)
            vkDestroyDescriptorPool(device, descriptor_pool, nullptr);
        if (set_layout)
            vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
        if (timestamps)
            vkDestroyQueryPool(device, timestamps, nullptr);
        if (fence)
            vkDestroyFence(device, fence, nullptr);
        if (pool)
            vkDestroyCommandPool(device, pool, nullptr);
        if (device && vkDestroyDevice)
            vkDestroyDevice(device, nullptr);
        if (instance && destroy_instance)
            destroy_instance(instance, nullptr);
        if (loader)
            FreeLibrary(loader);
    }
    void release(Buffer &b) {
        if (b.mapped)
            vkUnmapMemory(device, b.memory);
        if (b.buffer)
            vkDestroyBuffer(device, b.buffer, nullptr);
        if (b.memory)
            vkFreeMemory(device, b.memory, nullptr);
        b = {};
    }
    void create(Buffer &b, VkDeviceSize bytes, VkBufferUsageFlags usage, VkMemoryPropertyFlags flags) {
        b.size = std::max<VkDeviceSize>(bytes, 16);
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = b.size;
        info.usage = usage;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        check(vkCreateBuffer(device, &info, nullptr, &b.buffer));
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, b.buffer, &req);
        unsigned type = memory.memoryTypeCount;
        for (unsigned i = 0; i < memory.memoryTypeCount; i++)
            if ((req.memoryTypeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & flags) == flags) {
                type = i;
                break;
            }
        if (type == memory.memoryTypeCount)
            throw std::runtime_error("No navigation GPU memory type");
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = req.size;
        allocation.memoryTypeIndex = type;
        check(vkAllocateMemory(device, &allocation, nullptr, &b.memory));
        check(vkBindBufferMemory(device, b.buffer, b.memory, 0));
        if (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
            check(vkMapMemory(device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped));
        metrics.bytes += req.size;
    }
    void init() {
        loader = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!loader)
            throw std::runtime_error("Vulkan loader unavailable");
        auto get =
            reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(loader, "vkGetInstanceProcAddr"));
        const auto registered = original_instance.load();
        if (registered)
            get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(registered);
        if (!get)
            throw std::runtime_error("Vulkan entry unavailable");
        auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(get(nullptr, "vkCreateInstance"));
        if (registered)
            create_instance = reinterpret_cast<PFN_vkCreateInstance>(original_create.load());
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "Endfield navigation compute";
        app.apiVersion = VK_API_VERSION_1_0;
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ci.pApplicationInfo = &app;
        check(create_instance(&ci, nullptr, &instance));
#define INSTANCE(type, name)                                                                                 \
    auto name = reinterpret_cast<type>(get(instance, #name));                                                \
    if (!name)                                                                                               \
    throw std::runtime_error(#name " unavailable")
        destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(get(instance, "vkDestroyInstance"));
        INSTANCE(PFN_vkEnumeratePhysicalDevices, vkEnumeratePhysicalDevices);
        INSTANCE(PFN_vkGetPhysicalDeviceProperties, vkGetPhysicalDeviceProperties);
        INSTANCE(PFN_vkGetPhysicalDeviceMemoryProperties, vkGetPhysicalDeviceMemoryProperties);
        INSTANCE(PFN_vkGetPhysicalDeviceQueueFamilyProperties, vkGetPhysicalDeviceQueueFamilyProperties);
        INSTANCE(PFN_vkCreateDevice, vkCreateDevice);
        INSTANCE(PFN_vkGetDeviceProcAddr, vkGetDeviceProcAddr);
        if (registered)
            vkGetDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(original_device.load());
#undef INSTANCE
        unsigned count = 0;
        check(vkEnumeratePhysicalDevices(instance, &count, nullptr));
        if (!count)
            throw std::runtime_error("No navigation GPU");
        std::vector<VkPhysicalDevice> available(count);
        check(vkEnumeratePhysicalDevices(instance, &count, available.data()));
        VkPhysicalDevice physical = available.front();
        for (auto candidate : available) {
            VkPhysicalDeviceProperties p{};
            vkGetPhysicalDeviceProperties(candidate, &p);
            if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
                physical = candidate;
                break;
            }
        }
        vkGetPhysicalDeviceProperties(physical, &properties);
        vkGetPhysicalDeviceMemoryProperties(physical, &memory);
        metrics.device = properties.deviceName;
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
        unsigned family = count;
        for (unsigned i = 0; i < count; i++)
            if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
                if (family == count)
                    family = i;
                if (!(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                    family = i;
                    break;
                }
            }
        if (family == count)
            throw std::runtime_error("No navigation compute queue");
        float priority = 0;
        VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qi.queueFamilyIndex = family;
        qi.queueCount = 1;
        qi.pQueuePriorities = &priority;
        VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        di.queueCreateInfoCount = 1;
        di.pQueueCreateInfos = &qi;
        check(vkCreateDevice(physical, &di, nullptr, &device));
#define LOAD(name)                                                                                           \
    name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name));                                 \
    if (!name)                                                                                               \
        throw std::runtime_error(#name " unavailable");
        GPU_FUNCTIONS(LOAD)
#undef LOAD
        vkGetDeviceQueue(device, family, 0, &queue);
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.queueFamilyIndex = family;
        check(vkCreateCommandPool(device, &pi, nullptr, &pool));
        VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ca.commandPool = pool;
        ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ca.commandBufferCount = 1;
        check(vkAllocateCommandBuffers(device, &ca, &cmd));
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        check(vkCreateFence(device, &fi, nullptr, &fence));
        if (families[family].timestampValidBits) {
            auto bits = families[family].timestampValidBits;
            timestamp_mask = bits == 64 ? ~std::uint64_t{0} : ((std::uint64_t{1} << bits) - 1);
            VkQueryPoolCreateInfo ti{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            ti.queryType = VK_QUERY_TYPE_TIMESTAMP;
            ti.queryCount = 2;
            check(vkCreateQueryPool(device, &ti, nullptr, &timestamps));
        }
        std::array<VkDescriptorSetLayoutBinding, 4> bindings{};
        for (unsigned i = 0; i < 4; i++)
            bindings[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sl.bindingCount = 4;
        sl.pBindings = bindings.data();
        check(vkCreateDescriptorSetLayout(device, &sl, nullptr, &set_layout));
        VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4};
        VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dp.maxSets = 1;
        dp.poolSizeCount = 1;
        dp.pPoolSizes = &size;
        check(vkCreateDescriptorPool(device, &dp, nullptr, &descriptor_pool));
        VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        da.descriptorPool = descriptor_pool;
        da.descriptorSetCount = 1;
        da.pSetLayouts = &set_layout;
        check(vkAllocateDescriptorSets(device, &da, &set));
        VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 8};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &set_layout;
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &range;
        check(vkCreatePipelineLayout(device, &pl, nullptr, &layout));
        VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        sm.codeSize = sizeof(collision_comp_spv);
        sm.pCode = collision_comp_spv;
        check(vkCreateShaderModule(device, &sm, nullptr, &shader));
        VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        cp.layout = layout;
        cp.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                    nullptr,
                    0,
                    VK_SHADER_STAGE_COMPUTE_BIT,
                    shader,
                    "main",
                    nullptr};
        check(vkCreateComputePipelines(device, nullptr, 1, &cp, nullptr, &pipeline));
        auto host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        create(rays, capacity * sizeof(CollisionRay), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, host);
        create(results, capacity * sizeof(std::uint32_t), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, host);
        create(staging, 16 * 1024 * 1024, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, host);
    }
    void begin() {
        check(vkResetCommandPool(device, pool, 0));
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(cmd, &bi));
        if (timestamps) {
            vkCmdResetQueryPool(cmd, timestamps, 0, 2);
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timestamps, 0);
        }
    }
    double submit(const assets::Cancel &cancel) {
        if (timestamps)
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamps, 1);
        check(vkEndCommandBuffer(cmd));
        check(vkResetFences(device, 1, &fence));
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        auto t = Clock::now();
        check(vkQueueSubmit(queue, 1, &si, fence));
        bool cancelled = false;
        for (;;) {
            auto r = vkWaitForFences(device, 1, &fence, VK_TRUE, 1000000);
            if (r == VK_SUCCESS)
                break;
            if (r != VK_TIMEOUT)
                check(r);
            cancelled |= cancel && cancel();
        }
        metrics.wait_ms += ms(t);
        double duration = ms(t);
        if (timestamps) {
            std::uint64_t ticks[2]{};
            check(vkGetQueryPoolResults(device, timestamps, 0, 2, sizeof(ticks), ticks, sizeof(ticks[0]),
                                        VK_QUERY_RESULT_64_BIT));
            duration = ((ticks[1] - ticks[0]) & timestamp_mask) * properties.limits.timestampPeriod / 1e6;
        }
        metrics.gpu_ms += duration;
        metrics.max_batch_ms = std::max(metrics.max_batch_ms, duration);
        // A short queue submission is completed before honouring cancellation,
        // so resources can always be reclaimed without touching the game queue.
        if (cancelled)
            throw std::runtime_error("cancelled");
        assets::cancellation(cancel);
        return duration;
    }
    void upload_buffer(Buffer &destination, const void *data, VkDeviceSize bytes,
                       const assets::Cancel &cancel) {
        create(destination, bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        for (VkDeviceSize at = 0; at < bytes;) {
            assets::cancellation(cancel);
            auto n = std::min(staging.size, bytes - at);
            std::memcpy(staging.mapped, static_cast<const char *>(data) + at, static_cast<size_t>(n));
            begin();
            VkBufferCopy copy{0, at, n};
            vkCmdCopyBuffer(cmd, staging.buffer, destination.buffer, 1, &copy);
            VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
                                 1, &barrier, 0, nullptr, 0, nullptr);
            submit(cancel);
            at += n;
        }
    }
};
GpuCollision::GpuCollision() : impl(std::make_unique<Impl>()) {
    impl->init();
}
GpuCollision::~GpuCollision() = default;
void GpuCollision::upload(std::span<const auto_camera::Terrain::ComputeNode> nodes,
                          std::span<const auto_camera::Terrain::ComputeTriangle> triangles,
                          const assets::Cancel &cancel) {
    auto &p = *impl;
    if (nodes.empty() || triangles.empty())
        throw std::runtime_error("Empty navigation collision model");
    if (nodes.size_bytes() > p.properties.limits.maxStorageBufferRange ||
        triangles.size_bytes() > p.properties.limits.maxStorageBufferRange)
        throw std::runtime_error("Navigation collision model exceeds GPU buffer limit");
    p.upload_buffer(p.nodes, nodes.data(), nodes.size_bytes(), cancel);
    p.upload_buffer(p.triangles, triangles.data(), triangles.size_bytes(), cancel);
    p.node_count = static_cast<unsigned>(nodes.size());
    std::array<VkDescriptorBufferInfo, 4> buffers{};
    std::array<VkWriteDescriptorSet, 4> writes{};
    std::array<Impl::Buffer *, 4> source{&p.nodes, &p.triangles, &p.rays, &p.results};
    for (unsigned i = 0; i < 4; i++) {
        buffers[i] = {source[i]->buffer, 0, source[i]->size};
        writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[i].dstSet = p.set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo = &buffers[i];
    }
    p.vkUpdateDescriptorSets(p.device, 4, writes.data(), 0, nullptr);
}
std::vector<std::uint32_t> GpuCollision::trace(std::span<const CollisionRay> input,
                                               const assets::Cancel &cancel) {
    auto &p = *impl;
    if (!p.node_count)
        throw std::runtime_error("Navigation GPU not uploaded");
    std::vector<std::uint32_t> out(input.size());
    for (size_t at = 0; at < input.size();) {
        assets::cancellation(cancel);
        unsigned n = static_cast<unsigned>(std::min<size_t>(p.batch_size, input.size() - at));
        std::memcpy(p.rays.mapped, input.data() + at, n * sizeof(CollisionRay));
        p.begin();
        p.vkCmdBindPipeline(p.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
        p.vkCmdBindDescriptorSets(p.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, 1, &p.set, 0, nullptr);
        unsigned params[]{n, p.node_count};
        p.vkCmdPushConstants(p.cmd, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(params), params);
        p.vkCmdDispatch(p.cmd, (n + 63) / 64, 1, 1);
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        p.vkCmdPipelineBarrier(p.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                               &barrier, 0, nullptr, 0, nullptr);
        double duration = p.submit(cancel);
        std::memcpy(out.data() + at, p.results.mapped, n * sizeof(std::uint32_t));
        at += n;
        p.metrics.rays += n;
        ++p.metrics.batches;
        // Throughput first (explicit user preference). No artificial duty-cycle
        // sleep. One bounded dispatch in flight keeps cancellation responsive;
        // timestamps adapt the next batch towards roughly 2 ms of GPU work.
        if (duration > 2.0)
            p.batch_size = std::max(256u, p.batch_size / 2);
        else if (duration < 1.0 && p.batch_size < Impl::capacity)
            p.batch_size = std::min(Impl::capacity, p.batch_size + 2048);
    }
    return out;
}
const GpuCollisionStats &GpuCollision::stats() const {
    return impl->metrics;
}
} // namespace endfield_map::navigation
