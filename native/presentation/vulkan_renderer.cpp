#include "vulkan_device.hpp"
#include "ui.hpp"
#include <imgui_impl_vulkan.h>
#include "map_vert.hpp"
#include "map_frag.hpp"
#include "composite_vert.hpp"
#include "composite_frag.hpp"
#include "roi_frag.hpp"

namespace endfield_map::presentation::vk {
namespace {
VkFormat unorm(VkFormat f) {
    if (f == VK_FORMAT_B8G8R8A8_SRGB)
        return VK_FORMAT_B8G8R8A8_UNORM;
    if (f == VK_FORMAT_R8G8B8A8_SRGB)
        return VK_FORMAT_R8G8B8A8_UNORM;
    return f;
}
struct Mesh {
    std::shared_ptr<const SceneData> source;
    std::unique_ptr<Buffer> triangles, lines, sides;
};
struct Texture {
    Device *device = nullptr;
    VkDescriptorPool pool = nullptr;
    VkDescriptorSet descriptor = nullptr;
    std::unique_ptr<Image> image;
    std::shared_ptr<const PlanData> source;
    ~Texture() {
        if (descriptor)
            device->vkFreeDescriptorSets(device->handle, pool, 1, &descriptor);
    }
};
struct Flight {
    Device *device = nullptr;
    VkCommandPool pool = nullptr;
    VkCommandBuffer command = nullptr;
    VkFence fence = nullptr;
    VkSemaphore complete = nullptr;
    VkImageView back_view = nullptr;
    VkFramebuffer back_framebuffer = nullptr, overlay_framebuffer = nullptr;
    VkDescriptorSet composite_descriptor = nullptr;
    std::unique_ptr<Image> color, depth, resolved, original;
    std::vector<std::unique_ptr<Buffer>> uploads;
    std::shared_ptr<Mesh> mesh;
    std::shared_ptr<Texture> texture;
    std::unique_ptr<Image> roi_source, roi_target;
    std::unique_ptr<Buffer> roi_readback, diagnostic_readback;
    VkFramebuffer roi_framebuffer = nullptr;
    VkDescriptorSet roi_descriptor = nullptr;
    bool roi_pending = false, diagnostic_pending = false;
    std::uint64_t captured = 0;
    SampleState sample;
    unsigned roi_w = 0, roi_h = 0;
    unsigned w = 0, h = 0;
    bool submitted = false;
    VkQueryPool timing = nullptr;
    bool timing_pending = false;
    ~Flight() {
        auto &d = *device;
        if (submitted)
            d.vkWaitForFences(d.handle, 1, &fence, VK_TRUE, UINT64_MAX);
        if (timing)
            d.vkDestroyQueryPool(d.handle, timing, nullptr);
        if (back_framebuffer)
            d.vkDestroyFramebuffer(d.handle, back_framebuffer, nullptr);
        if (overlay_framebuffer)
            d.vkDestroyFramebuffer(d.handle, overlay_framebuffer, nullptr);
        if (back_view)
            d.vkDestroyImageView(d.handle, back_view, nullptr);
        if (roi_framebuffer)
            d.vkDestroyFramebuffer(d.handle, roi_framebuffer, nullptr);
        if (fence)
            d.vkDestroyFence(d.handle, fence, nullptr);
        if (complete)
            d.vkDestroySemaphore(d.handle, complete, nullptr);
        if (pool)
            d.vkDestroyCommandPool(d.handle, pool, nullptr);
    }
};
} // namespace
class SwapRenderer final : public Gpu {
    Swap &swap;
    Queue queue;
    Device &d;
    std::unique_ptr<Ui> ui;
    bool imgui_ready = false;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    VkRenderPass overlay_pass = nullptr, back_pass = nullptr, roi_pass = nullptr;
    VkDescriptorPool gui_pool = nullptr, composite_pool = nullptr;
    VkDescriptorSetLayout composite_layout = nullptr;
    VkPipelineLayout map_layout = nullptr, composite_pipeline_layout = nullptr;
    VkPipeline map_pipeline = nullptr, line_pipeline = nullptr, composite_pipeline = nullptr,
               roi_pipeline = nullptr;
    VkSampler sampler = nullptr;
    std::vector<std::unique_ptr<Flight>> flights;
    std::vector<unsigned> next_slot;
    Flight *current = nullptr;
    Frame ui_frame;
    std::shared_ptr<Mesh> mesh;
    std::shared_ptr<Texture> plan;
    ULONGLONG next_roi = 0;
    void render_passes() {
        VkAttachmentDescription attachments[3]{};
        attachments[0].format = VK_FORMAT_R8G8B8A8_UNORM;
        attachments[0].samples = samples;
        attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[0].storeOp = samples == VK_SAMPLE_COUNT_1_BIT ? VK_ATTACHMENT_STORE_OP_STORE
                                                                  : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachments[0].finalLayout = samples == VK_SAMPLE_COUNT_1_BIT
                                         ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                         : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        attachments[1].format = VK_FORMAT_D32_SFLOAT;
        attachments[1].samples = samples;
        attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        attachments[2] = attachments[0];
        attachments[2].samples = VK_SAMPLE_COUNT_1_BIT;
        attachments[2].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[2].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachments[2].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
            depth{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL},
            resolve{2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &color;
        sub.pDepthStencilAttachment = &depth;
        if (samples != VK_SAMPLE_COUNT_1_BIT)
            sub.pResolveAttachments = &resolve;
        VkSubpassDependency deps[2]{};
        deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
        deps[0].dstSubpass = 0;
        deps[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        deps[0].dstStageMask =
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
        deps[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        deps[0].dstAccessMask =
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        deps[1].srcSubpass = 0;
        deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        info.attachmentCount = samples == VK_SAMPLE_COUNT_1_BIT ? 2 : 3;
        info.pAttachments = attachments;
        info.subpassCount = 1;
        info.pSubpasses = &sub;
        info.dependencyCount = 2;
        info.pDependencies = deps;
        check(d.vkCreateRenderPass(d.handle, &info, nullptr, &overlay_pass));
        VkAttachmentDescription back{};
        back.format = swap.format;
        back.samples = VK_SAMPLE_COUNT_1_BIT;
        back.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        back.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        back.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        back.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        back.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        back.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        sub.pDepthStencilAttachment = nullptr;
        sub.pResolveAttachments = nullptr;
        info.attachmentCount = 1;
        info.pAttachments = &back;
        info.dependencyCount = 0;
        info.pDependencies = nullptr;
        check(d.vkCreateRenderPass(d.handle, &info, nullptr, &back_pass));
        back.format = VK_FORMAT_R8G8B8A8_UNORM;
        back.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        back.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        back.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        deps[0] = {};
        deps[0].srcSubpass = 0;
        deps[0].dstSubpass = VK_SUBPASS_EXTERNAL;
        deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        deps[0].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
        deps[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        deps[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        info.dependencyCount = 1;
        info.pDependencies = deps;
        check(d.vkCreateRenderPass(d.handle, &info, nullptr, &roi_pass));
    }
    VkPipeline pipeline(VkRenderPass pass, VkPipelineLayout layout, std::span<const std::uint32_t> vertex,
                        std::span<const std::uint32_t> fragment, bool map, bool lines = false) {
        VkShaderModule vs = nullptr, ps = nullptr;
        auto cleanup = [&] {
            if (vs)
                d.vkDestroyShaderModule(d.handle, vs, nullptr);
            if (ps)
                d.vkDestroyShaderModule(d.handle, ps, nullptr);
        };
        try {
            VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            module.codeSize = vertex.size_bytes();
            module.pCode = vertex.data();
            check(d.vkCreateShaderModule(d.handle, &module, nullptr, &vs));
            module.codeSize = fragment.size_bytes();
            module.pCode = fragment.data();
            check(d.vkCreateShaderModule(d.handle, &module, nullptr, &ps));
            VkPipelineShaderStageCreateInfo stages[2]{};
            stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[0].module = vs;
            stages[1].module = ps;
            stages[0].pName = stages[1].pName = "main";
            VkVertexInputBindingDescription binding{0, sizeof(assets::Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
            VkVertexInputAttributeDescription attributes[] = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
                                                              {1, 0, VK_FORMAT_R8G8B8A8_UNORM, 12}};
            VkPipelineVertexInputStateCreateInfo input{
                VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            if (map) {
                input.vertexBindingDescriptionCount = 1;
                input.pVertexBindingDescriptions = &binding;
                input.vertexAttributeDescriptionCount = 2;
                input.pVertexAttributeDescriptions = attributes;
            }
            VkPipelineInputAssemblyStateCreateInfo assembly{
                VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            assembly.topology = lines ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            viewport.viewportCount = viewport.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo raster{
                VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            raster.polygonMode = VK_POLYGON_MODE_FILL;
            raster.cullMode = VK_CULL_MODE_NONE;
            raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            raster.lineWidth = 1;
            VkPipelineMultisampleStateCreateInfo msaa{
                VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            msaa.rasterizationSamples = map ? samples : VK_SAMPLE_COUNT_1_BIT;
            VkPipelineDepthStencilStateCreateInfo depth{
                VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            depth.depthTestEnable = depth.depthWriteEnable = map;
            depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
            VkPipelineColorBlendAttachmentState blend{};
            blend.blendEnable = map;
            blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blend.colorBlendOp = blend.alphaBlendOp = VK_BLEND_OP_ADD;
            blend.colorWriteMask = 15;
            VkPipelineColorBlendStateCreateInfo blends{
                VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            blends.attachmentCount = 1;
            blends.pAttachments = &blend;
            VkDynamicState dynamic_states[]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            dynamic.dynamicStateCount = 2;
            dynamic.pDynamicStates = dynamic_states;
            VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            info.stageCount = 2;
            info.pStages = stages;
            info.pVertexInputState = &input;
            info.pInputAssemblyState = &assembly;
            info.pViewportState = &viewport;
            info.pRasterizationState = &raster;
            info.pMultisampleState = &msaa;
            info.pDepthStencilState = &depth;
            info.pColorBlendState = &blends;
            info.pDynamicState = &dynamic;
            info.layout = layout;
            info.renderPass = pass;
            VkPipeline result = nullptr;
            check(d.vkCreateGraphicsPipelines(d.handle, nullptr, 1, &info, nullptr, &result));
            cleanup();
            return result;
        } catch (...) {
            cleanup();
            throw;
        }
    }
    void descriptors() {
        VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 256};
        VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pool.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        pool.maxSets = 128;
        pool.poolSizeCount = 1;
        pool.pPoolSizes = &size;
        check(d.vkCreateDescriptorPool(d.handle, &pool, nullptr, &gui_pool));
        check(d.vkCreateDescriptorPool(d.handle, &pool, nullptr, &composite_pool));
        VkDescriptorSetLayoutBinding bindings[2]{};
        for (unsigned i = 0; i < 2; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        layout.bindingCount = 2;
        layout.pBindings = bindings;
        check(d.vkCreateDescriptorSetLayout(d.handle, &layout, nullptr, &composite_layout));
        VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT, 0, 64};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &push;
        check(d.vkCreatePipelineLayout(d.handle, &pl, nullptr, &map_layout));
        push = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &composite_layout;
        check(d.vkCreatePipelineLayout(d.handle, &pl, nullptr, &composite_pipeline_layout));
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.maxLod = 1;
        check(d.vkCreateSampler(d.handle, &si, nullptr, &sampler));
    }
    void create_flights() {
        // Acquiring an image may return before its semaphore is signalled.
        // Do not mistake an earlier overlay's pending fence for permission to
        // omit the next HUD. Keep bounded command/vertex storage for queued frames.
        next_slot.resize(swap.images.size(), 0);
        for (unsigned slot = 0; slot < 3; ++slot)
            for (auto image : swap.images) {
                auto f = std::make_unique<Flight>();
                f->device = &d;
                if (d.families[queue.family].timestampValidBits) {
                    VkQueryPoolCreateInfo query{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                    query.queryType = VK_QUERY_TYPE_TIMESTAMP;
                    query.queryCount = 2;
                    check(d.vkCreateQueryPool(d.handle, &query, nullptr, &f->timing));
                }
                VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
                pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
                pool.queueFamilyIndex = queue.family;
                check(d.vkCreateCommandPool(d.handle, &pool, nullptr, &f->pool));
                VkCommandBufferAllocateInfo cmd{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                cmd.commandPool = f->pool;
                cmd.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                cmd.commandBufferCount = 1;
                check(d.vkAllocateCommandBuffers(d.handle, &cmd, &f->command));
                VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
                check(d.vkCreateFence(d.handle, &fence, nullptr, &f->fence));
                VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
                check(d.vkCreateSemaphore(d.handle, &semaphore, nullptr, &f->complete));
                VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
                view.image = image;
                view.viewType = VK_IMAGE_VIEW_TYPE_2D;
                view.format = swap.format;
                view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                check(d.vkCreateImageView(d.handle, &view, nullptr, &f->back_view));
                VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
                fb.renderPass = back_pass;
                fb.attachmentCount = 1;
                fb.pAttachments = &f->back_view;
                fb.width = swap.extent.width;
                fb.height = swap.extent.height;
                fb.layers = 1;
                check(d.vkCreateFramebuffer(d.handle, &fb, nullptr, &f->back_framebuffer));
                VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
                allocate.descriptorPool = composite_pool;
                allocate.descriptorSetCount = 1;
                allocate.pSetLayouts = &composite_layout;
                check(d.vkAllocateDescriptorSets(d.handle, &allocate, &f->composite_descriptor));
                flights.push_back(std::move(f));
            }
    }
    void surfaces(Flight &f, unsigned w, unsigned h) {
        if (f.w == w && f.h == h)
            return;
        if (f.overlay_framebuffer) {
            d.vkDestroyFramebuffer(d.handle, f.overlay_framebuffer, nullptr);
            f.overlay_framebuffer = nullptr;
        }
        f.color =
            std::make_unique<Image>(d, w, h, VK_FORMAT_R8G8B8A8_UNORM,
                                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                        (samples == VK_SAMPLE_COUNT_1_BIT ? VK_IMAGE_USAGE_SAMPLED_BIT : 0),
                                    VK_IMAGE_ASPECT_COLOR_BIT, samples);
        f.depth = std::make_unique<Image>(d, w, h, VK_FORMAT_D32_SFLOAT,
                                          VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                          VK_IMAGE_ASPECT_DEPTH_BIT, samples);
        if (samples != VK_SAMPLE_COUNT_1_BIT)
            f.resolved = std::make_unique<Image>(
                d, w, h, VK_FORMAT_R8G8B8A8_UNORM,
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
        f.original = std::make_unique<Image>(d, w, h, unorm(swap.format),
                                             VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                             VK_IMAGE_ASPECT_COLOR_BIT);
        VkImageView attachments[]{f.color->view, f.depth->view, f.resolved ? f.resolved->view : nullptr};
        VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        info.renderPass = overlay_pass;
        info.attachmentCount = samples == VK_SAMPLE_COUNT_1_BIT ? 2 : 3;
        info.pAttachments = attachments;
        info.width = w;
        info.height = h;
        info.layers = 1;
        check(d.vkCreateFramebuffer(d.handle, &info, nullptr, &f.overlay_framebuffer));
        VkDescriptorImageInfo images[] = {
            {sampler, f.original->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {sampler, f.resolved ? f.resolved->view : f.color->view,
             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
        VkWriteDescriptorSet writes[2]{};
        for (unsigned i = 0; i < 2; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = f.composite_descriptor;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[i].pImageInfo = &images[i];
        }
        d.vkUpdateDescriptorSets(d.handle, 2, writes, 0, nullptr);
        f.w = w;
        f.h = h;
    }
    std::unique_ptr<Buffer> upload_vertices(const std::vector<assets::Vertex> &data) {
        if (data.empty())
            return {};
        auto bytes = data.size() * sizeof(assets::Vertex);
        assets::checked_size(bytes);
        auto staging = std::make_unique<Buffer>(d, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        staging->write(data.data(), bytes);
        auto target = std::make_unique<Buffer>(
            d, bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkBufferCopy copy{0, 0, bytes};
        d.vkCmdCopyBuffer(current->command, staging->handle, target->handle, 1, &copy);
        VkBufferMemoryBarrier b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.buffer = target->handle;
        b.size = VK_WHOLE_SIZE;
        d.vkCmdPipelineBarrier(current->command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 0, nullptr, 1, &b, 0, nullptr);
        current->uploads.push_back(std::move(staging));
        return target;
    }
    void upload_mesh(const std::shared_ptr<const SceneData> &source) {
        if (!source) {
            mesh.reset();
            return;
        }
        if (mesh && mesh->source == source)
            return;
        auto next = std::make_shared<Mesh>();
        next->source = source;
        next->triangles = upload_vertices(source->mesh.triangles);
        next->lines = upload_vertices(source->mesh.lines);
        next->sides = upload_vertices(source->mesh.sides);
        mesh = std::move(next);
    }
    float color_mode() const {
        return swap.space == VK_COLOR_SPACE_HDR10_ST2084_EXT           ? 2.f
               : swap.space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT ? 1.f
                                                                       : 0.f;
    }
    void completed_readback(Flight &f) {
        if (f.roi_pending) {
            f.roi_pending = false;
            if (state().needs_roi && GetTickCount64() - f.captured <= 700) {
                auto frame = std::make_shared<RoiFrame>();
                frame->sample = f.sample;
                frame->captured_ms = f.captured;
                frame->image = {480, 430, assets::Bytes(480 * 430 * 4)};
                f.roi_readback->read(frame->image.rgba.data(), frame->image.rgba.size());
                publish_roi(frame);
            }
        }
        if (f.diagnostic_pending) {
            f.diagnostic_pending = false;
            auto image = std::make_shared<assets::Image>();
            image->width = swap.extent.width;
            image->height = swap.extent.height;
            image->rgba.resize(size_t(image->width) * image->height * 4);
            f.diagnostic_readback->read(image->rgba.data(), image->rgba.size());
            if (unorm(swap.format) == VK_FORMAT_B8G8R8A8_UNORM)
                for (size_t i = 0; i < image->rgba.size(); i += 4)
                    std::swap(image->rgba[i], image->rgba[i + 2]);
            state().diagnostic_image.store(image);
        }
    }
    void image_readback(Flight &f, VkImage image, Buffer &buffer, unsigned width, unsigned height) {
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {width, height, 1};
        d.vkCmdCopyImageToBuffer(f.command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer.handle, 1,
                                 &region);
        VkBufferMemoryBarrier memory{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        memory.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        memory.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        memory.srcQueueFamilyIndex = memory.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        memory.buffer = buffer.handle;
        memory.size = VK_WHOLE_SIZE;
        d.vkCmdPipelineBarrier(f.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0,
                               nullptr, 1, &memory, 0, nullptr);
    }
    bool capture_roi(Flight &f, unsigned index) {
        auto sample = state().read_sample();
        if (!state().needs_roi || GetTickCount64() < next_roi || !sample.valid || sample.main_hud == 0 ||
            sample.tier >= 0)
            return false;
        unsigned w = std::min(swap.extent.width, unsigned(std::lround(swap.extent.height * 480. / 1440))),
                 h = std::min(swap.extent.height, unsigned(std::lround(swap.extent.height * 430. / 1440)));
        if (w < 110 || !h)
            return false;
        next_roi = GetTickCount64() + 250;
        if (!f.roi_target) {
            f.roi_target =
                std::make_unique<Image>(d, 480, 430, VK_FORMAT_R8G8B8A8_UNORM,
                                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                        VK_IMAGE_ASPECT_COLOR_BIT);
            f.roi_readback = std::make_unique<Buffer>(d, 480 * 430 * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fb.renderPass = roi_pass;
            fb.attachmentCount = 1;
            fb.pAttachments = &f.roi_target->view;
            fb.width = 480;
            fb.height = 430;
            fb.layers = 1;
            check(d.vkCreateFramebuffer(d.handle, &fb, nullptr, &f.roi_framebuffer));
            VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            allocate.descriptorPool = composite_pool;
            allocate.descriptorSetCount = 1;
            allocate.pSetLayouts = &composite_layout;
            check(d.vkAllocateDescriptorSets(d.handle, &allocate, &f.roi_descriptor));
        }
        if (w != f.roi_w || h != f.roi_h) {
            f.roi_source = std::make_unique<Image>(
                d, w, h, unorm(swap.format), VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                VK_IMAGE_ASPECT_COLOR_BIT);
            VkDescriptorImageInfo image{sampler, f.roi_source->view,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = f.roi_descriptor;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &image;
            d.vkUpdateDescriptorSets(d.handle, 1, &write, 0, nullptr);
            f.roi_w = w;
            f.roi_h = h;
        }
        barrier(d, f.command, swap.images[index], VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, VK_ACCESS_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        barrier(d, f.command, f.roi_source->handle, VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkImageCopy copy{};
        copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.extent = {w, h, 1};
        d.vkCmdCopyImage(f.command, swap.images[index], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         f.roi_source->handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        barrier(d, f.command, f.roi_source->handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        barrier(d, f.command, swap.images[index], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_READ_BIT, 0,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        begin.renderPass = roi_pass;
        begin.framebuffer = f.roi_framebuffer;
        begin.renderArea = {{0, 0}, {480, 430}};
        d.vkCmdBeginRenderPass(f.command, &begin, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport vp{0, 0, 480, 430, 0, 1};
        VkRect2D clip{{0, 0}, {480, 430}};
        d.vkCmdSetViewport(f.command, 0, 1, &vp);
        d.vkCmdSetScissor(f.command, 0, 1, &clip);
        d.vkCmdBindPipeline(f.command, VK_PIPELINE_BIND_POINT_GRAPHICS, roi_pipeline);
        d.vkCmdBindDescriptorSets(f.command, VK_PIPELINE_BIND_POINT_GRAPHICS, composite_pipeline_layout, 0, 1,
                                  &f.roi_descriptor, 0, nullptr);
        std::array<float, 4> parameters{color_mode(), 200, 0, 0};
        d.vkCmdPushConstants(f.command, composite_pipeline_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16,
                             parameters.data());
        d.vkCmdDraw(f.command, 3, 1, 0, 0);
        d.vkCmdEndRenderPass(f.command);
        image_readback(f, f.roi_target->handle, *f.roi_readback, 480, 430);
        f.roi_pending = true;
        f.sample = sample;
        f.captured = GetTickCount64();
        return true;
    }
    void diagnostic(Flight &f, unsigned index) {
        if (!state().diagnostic_capture.exchange(false))
            return;
        if (unorm(swap.format) != VK_FORMAT_R8G8B8A8_UNORM && unorm(swap.format) != VK_FORMAT_B8G8R8A8_UNORM)
            return;
        if (!f.diagnostic_readback)
            f.diagnostic_readback = std::make_unique<Buffer>(
                d, size_t(swap.extent.width) * swap.extent.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        barrier(d, f.command, swap.images[index], VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
        image_readback(f, swap.images[index], *f.diagnostic_readback, swap.extent.width, swap.extent.height);
        barrier(d, f.command, swap.images[index], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_READ_BIT, 0,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        f.diagnostic_pending = true;
    }
    VkSemaphore submit(Flight &f, std::span<const VkSemaphore> waits) {
        TimingScope measured{state().cpu_context};
        if (f.timing) {
            d.vkCmdWriteTimestamp(f.command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, f.timing, 1);
            f.timing_pending = true;
        }
        check(d.vkEndCommandBuffer(f.command));
        std::vector<VkPipelineStageFlags> stages(waits.size(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.waitSemaphoreCount = unsigned(waits.size());
        info.pWaitSemaphores = waits.data();
        info.pWaitDstStageMask = stages.data();
        info.commandBufferCount = 1;
        info.pCommandBuffers = &f.command;
        info.signalSemaphoreCount = 1;
        info.pSignalSemaphores = &f.complete;
        check(d.vkResetFences(d.handle, 1, &f.fence));
        check(d.vkQueueSubmit(queue.handle, 1, &info, f.fence));
        f.submitted = true;
        return f.complete;
    }
    void cleanup() {
        // Only lifecycle teardown waits, never ordinary presentation. The game
        // must stop using a swapchain before destroying it, per the Vulkan API.
        if (ui)
            ui->activate();
        for (auto &f : flights)
            if (f->submitted)
                d.vkWaitForFences(d.handle, 1, &f->fence, VK_TRUE, UINT64_MAX);
        // Present consumes binary semaphores asynchronously, beyond submit fences.
        if (!flights.empty())
            d.vkQueueWaitIdle(queue.handle);
        flights.clear();
        mesh.reset();
        plan.reset();
        if (imgui_ready) {
            ImGui_ImplVulkan_Shutdown();
            imgui_ready = false;
        }
        ui.reset();
        for (auto p : {map_pipeline, line_pipeline, composite_pipeline, roi_pipeline})
            if (p)
                d.vkDestroyPipeline(d.handle, p, nullptr);
        if (map_layout)
            d.vkDestroyPipelineLayout(d.handle, map_layout, nullptr);
        if (composite_pipeline_layout)
            d.vkDestroyPipelineLayout(d.handle, composite_pipeline_layout, nullptr);
        if (composite_layout)
            d.vkDestroyDescriptorSetLayout(d.handle, composite_layout, nullptr);
        if (gui_pool)
            d.vkDestroyDescriptorPool(d.handle, gui_pool, nullptr);
        if (composite_pool)
            d.vkDestroyDescriptorPool(d.handle, composite_pool, nullptr);
        if (sampler)
            d.vkDestroySampler(d.handle, sampler, nullptr);
        if (overlay_pass)
            d.vkDestroyRenderPass(d.handle, overlay_pass, nullptr);
        if (back_pass)
            d.vkDestroyRenderPass(d.handle, back_pass, nullptr);
        if (roi_pass)
            d.vkDestroyRenderPass(d.handle, roi_pass, nullptr);
    }

  public:
    SwapRenderer(Swap &s, const Queue &q) : swap(s), queue(q), d(*q.device) {
        try {
            if (swap.sharing == VK_SHARING_MODE_CONCURRENT)
                assets::require(std::find(swap.sharing_families.begin(), swap.sharing_families.end(),
                                          q.family) != swap.sharing_families.end(),
                                "Presentation queue does not own this Vulkan image");
            assets::require(swap.space == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR ||
                                swap.space == VK_COLOR_SPACE_HDR10_ST2084_EXT ||
                                swap.space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT,
                            "Unsupported Vulkan color space");
            if ((d.properties.limits.framebufferColorSampleCounts &
                 d.properties.limits.framebufferDepthSampleCounts & VK_SAMPLE_COUNT_4_BIT) != 0)
                samples = VK_SAMPLE_COUNT_4_BIT;
            render_passes();
            descriptors();
            map_pipeline = pipeline(overlay_pass, map_layout, map_vert_spv, map_frag_spv, true);
            line_pipeline = pipeline(overlay_pass, map_layout, map_vert_spv, map_frag_spv, true, true);
            composite_pipeline =
                pipeline(back_pass, composite_pipeline_layout, composite_vert_spv, composite_frag_spv, false);
            roi_pipeline =
                pipeline(roi_pass, composite_pipeline_layout, composite_vert_spv, roi_frag_spv, false);
            create_flights();
            ui = std::make_unique<Ui>(swap.window);
            ui->activate();
            assets::require(ImGui_ImplVulkan_LoadFunctions(
                                d.instance->api,
                                [](const char *name, void *arg) -> PFN_vkVoidFunction {
                                    auto *d = static_cast<Device *>(arg);
                                    auto fn = device_proc(d->handle, name);
                                    return fn ? fn : instance_proc(d->instance->handle, name);
                                },
                                &d),
                            "Cannot load Vulkan UI functions");
            ImGui_ImplVulkan_InitInfo info{};
            info.ApiVersion = d.instance->api;
            info.Instance = d.instance->handle;
            info.PhysicalDevice = d.physical;
            info.Device = d.handle;
            info.QueueFamily = queue.family;
            info.Queue = queue.handle;
            info.DescriptorPool = gui_pool;
            info.MinImageCount = 2;
            info.ImageCount = unsigned(flights.size());
            info.PipelineInfoMain.RenderPass = overlay_pass;
            info.PipelineInfoMain.MSAASamples = samples;
            info.CheckVkResultFn = check;
            assets::require(ImGui_ImplVulkan_Init(&info), "Cannot initialize native Vulkan UI");
            imgui_ready = true;
        } catch (...) {
            cleanup();
            throw;
        }
    }
    ~SwapRenderer() {
        cleanup();
    }
    ImTextureID plan_texture(const std::shared_ptr<const PlanData> &source) override {
        if (!plan || plan->source != source) {
            auto next = std::make_shared<Texture>();
            next->device = &d;
            next->pool = gui_pool;
            next->source = source;
            auto &img = source->image;
            next->image = std::make_unique<Image>(
                d, img.width, img.height, VK_FORMAT_R8G8B8A8_UNORM,
                VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
            auto upload = std::make_unique<Buffer>(d, img.rgba.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                       VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            upload->write(img.rgba.data(), img.rgba.size());
            barrier(d, current->command, next->image->handle, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageExtent = {img.width, img.height, 1};
            d.vkCmdCopyBufferToImage(current->command, upload->handle, next->image->handle,
                                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            barrier(d, current->command, next->image->handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            next->descriptor = ImGui_ImplVulkan_AddTexture(sampler, next->image->view,
                                                           VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            current->uploads.push_back(std::move(upload));
            plan = next;
        }
        current->texture = plan;
        return reinterpret_cast<ImTextureID>(plan->descriptor);
    }
    void draw_map(const DrawPass &p) override {
        if (!current->mesh)
            return;
        auto &m = *current->mesh;
        auto cmd = current->command;
        auto matrix = p.view.matrix(p.target, p.opacity, p.mode);
        VkViewport viewport{
            0, 0, float(current->w), float(current->h), p.mode == 3 ? 0.f : .5f, p.mode == 3 ? .49f : 1.f};
        d.vkCmdSetViewport(cmd, 0, 1, &viewport);
        VkRect2D clip{{int(p.view.rect.x - p.target.x), int(p.view.rect.y - p.target.y)},
                      {unsigned(std::max(0.f, p.view.rect.w)), unsigned(std::max(0.f, p.view.rect.h))}};
        d.vkCmdSetScissor(cmd, 0, 1, &clip);
        d.vkCmdPushConstants(cmd, map_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 64, matrix.data());
        auto draw = [&](const std::unique_ptr<Buffer> &b, unsigned count, VkPipeline pipeline) {
            if (!b || !count)
                return;
            VkDeviceSize zero = 0;
            d.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            d.vkCmdBindVertexBuffers(cmd, 0, 1, &b->handle, &zero);
            d.vkCmdDraw(cmd, count, 1, 0, 0);
        };
        draw(m.triangles, unsigned(m.source->mesh.triangles.size()), map_pipeline);
        if (p.mode != 1)
            draw(m.sides, unsigned(m.source->mesh.sides.size()), map_pipeline);
        draw(m.lines, unsigned(m.source->mesh.lines.size()), line_pipeline);
    }
    std::optional<VkSemaphore> present(unsigned index, std::span<const VkSemaphore> waits) {
        TimingScope cpu_time{state().cpu};
        assets::require(index < swap.images.size(), "Invalid acquired Vulkan image");
        Flight *available = nullptr;
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            auto slot = next_slot[index];
            next_slot[index] = (slot + 1) % 3;
            auto &candidate = *flights[index + slot * swap.images.size()];
            auto status = d.vkGetFenceStatus(d.handle, candidate.fence);
            if (status == VK_SUCCESS) {
                available = &candidate;
                break;
            }
            if (status != VK_NOT_READY)
                check(status);
        }
        if (!available) {
            state().busy_frames.fetch_add(1);
            return {};
        }
        auto &f = *available;
        if (f.timing_pending) {
            std::array<std::uint64_t, 2> ticks{};
            if (d.vkGetQueryPoolResults(d.handle, f.timing, 0, 2, sizeof(ticks), ticks.data(), 8,
                                        VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
                unsigned bits = d.families[queue.family].timestampValidBits;
                auto mask = bits >= 64 ? ~0ull : (1ull << bits) - 1;
                state().gpu.add(std::uint64_t(((ticks[1] - ticks[0]) & mask) *
                                              double(d.properties.limits.timestampPeriod)));
            }
            f.timing_pending = false;
        }
        completed_readback(f);
        f.submitted = false;
        f.uploads.clear();
        f.texture.reset();
        f.mesh.reset();
        current = &f;
        check(d.vkResetCommandPool(d.handle, f.pool, 0));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(d.vkBeginCommandBuffer(f.command, &begin));
        if (f.timing) {
            d.vkCmdResetQueryPool(f.command, f.timing, 0, 2);
            d.vkCmdWriteTimestamp(f.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, f.timing, 0);
        }
        bool captured = capture_roi(f, index);
        ui->activate();
        ImGui_ImplVulkan_NewFrame();
        {
            TimingScope measured{state().cpu_ui};
            ui_frame = ui->frame(swap.extent.width, swap.extent.height, *this, "Vulkan");
        }
        if (!ui_frame.visible) {
            if (captured)
                return submit(f, waits);
            check(d.vkEndCommandBuffer(f.command));
            return {};
        }
        upload_mesh(ui_frame.scene);
        f.mesh = mesh;
        auto r = ui_frame.rect;
        unsigned x = unsigned(std::max(0.f, std::floor(r.x))), y = unsigned(std::max(0.f, std::floor(r.y))),
                 w = std::min(unsigned(std::ceil(r.w)), swap.extent.width - x),
                 h = std::min(unsigned(std::ceil(r.h)), swap.extent.height - y);
        assets::require(w && h, "Empty Vulkan map surface");
        surfaces(f, w, h);
        barrier(d, f.command, swap.images[index], VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, VK_ACCESS_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        barrier(d, f.command, f.original->handle, VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkImageCopy copy{};
        copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.srcOffset = {int(x), int(y), 0};
        copy.extent = {w, h, 1};
        d.vkCmdCopyImage(f.command, swap.images[index], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         f.original->handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        barrier(d, f.command, f.original->handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        barrier(d, f.command, swap.images[index], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        VkClearValue clears[3]{};
        clears[1].depthStencil = {1, 0};
        VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        pass.renderPass = overlay_pass;
        pass.framebuffer = f.overlay_framebuffer;
        pass.renderArea = {{0, 0}, {w, h}};
        pass.clearValueCount = 3;
        pass.pClearValues = clears;
        d.vkCmdBeginRenderPass(f.command, &pass, VK_SUBPASS_CONTENTS_INLINE);
        ImGui_ImplVulkan_RenderDrawData(ui_frame.draw, f.command);
        d.vkCmdEndRenderPass(f.command);
        pass.renderPass = back_pass;
        pass.framebuffer = f.back_framebuffer;
        pass.renderArea = {{0, 0}, swap.extent};
        pass.clearValueCount = 0;
        pass.pClearValues = nullptr;
        d.vkCmdBeginRenderPass(f.command, &pass, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport vp{float(x), float(y), float(w), float(h), 0, 1};
        VkRect2D clip{{int(x), int(y)}, {w, h}};
        d.vkCmdSetViewport(f.command, 0, 1, &vp);
        d.vkCmdSetScissor(f.command, 0, 1, &clip);
        d.vkCmdBindPipeline(f.command, VK_PIPELINE_BIND_POINT_GRAPHICS, composite_pipeline);
        d.vkCmdBindDescriptorSets(f.command, VK_PIPELINE_BIND_POINT_GRAPHICS, composite_pipeline_layout, 0, 1,
                                  &f.composite_descriptor, 0, nullptr);
        std::array<float, 4> parameters{
            color_mode(), 200,
            swap.format == VK_FORMAT_R8G8B8A8_SRGB || swap.format == VK_FORMAT_B8G8R8A8_SRGB ? 1.f : 0.f, 0};
        d.vkCmdPushConstants(f.command, composite_pipeline_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16,
                             parameters.data());
        d.vkCmdDraw(f.command, 3, 1, 0, 0);
        d.vkCmdEndRenderPass(f.command);
        diagnostic(f, index);
        auto complete = submit(f, waits);
        state().backend = 2;
        state().drawn_frames.fetch_add(1);
        return complete;
    }
};
std::shared_ptr<SwapRenderer> create_renderer(Swap &swap, const Queue &queue) {
    return std::make_shared<SwapRenderer>(swap, queue);
}
std::optional<VkSemaphore> render(SwapRenderer &renderer, unsigned index,
                                  std::span<const VkSemaphore> waits) {
    return renderer.present(index, waits);
}
} // namespace endfield_map::presentation::vk
