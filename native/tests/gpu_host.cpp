#include "presentation/graphics.hpp"
#include "presentation/state.hpp"
#include "presentation/view.hpp"
#include "auto_camera/terrain.hpp"
#include "presentation/vulkan_device.hpp"
#include <d3d11.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <iostream>
#include <chrono>
#include <fstream>
#include <numbers>
#include <optional>

using namespace endfield_map;
using Microsoft::WRL::ComPtr;
namespace {
bool motion = false;
std::optional<float> fixed_facing;
float fixed_yaw = 0;
assets::Point motion_origin{};
void hr(HRESULT r) {
    if (FAILED(r))
        throw std::runtime_error("Test DX11 failure " + std::to_string(unsigned(r)));
}
void pump() {
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}
HWND window(unsigned w, unsigned h) {
    WNDCLASSW c{};
    c.lpfnWndProc = DefWindowProcW;
    c.hInstance = GetModuleHandleW(nullptr);
    c.lpszClassName = L"EndfieldMap.NativeGpuTest";
    RegisterClassW(&c);
    RECT r{0, 0, LONG(w), LONG(h)};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    auto hwnd = CreateWindowExW(0, c.lpszClassName, L"Endfield Map GPU Test", WS_OVERLAPPEDWINDOW, 0, 0,
                                r.right - r.left, r.bottom - r.top, nullptr, nullptr, c.hInstance, nullptr);
    win32::check(hwnd != nullptr, "Create GPU test HWND");
    return hwnd;
}
void sample(unsigned frame) {
    auto s = presentation::state().read_sample();
    if (motion) {
        if (!frame)
            motion_origin = {s.x, s.y, s.z};
        s.x = motion_origin.x + std::sin(float(frame) * .017f) * 12;
        s.z = motion_origin.z + std::cos(float(frame) * .017f) * 12;
        float angle = float(frame) * .011f;
        s.facing = HorizontalDirection::from(std::sin(angle), std::cos(angle));
        float c = std::cos(angle * .6f), t = std::sin(angle * .6f);
        s.camera = {{c, 0, t}, {-.5f * t, .8660254f, .5f * c}};
    } else if (fixed_facing) {
        float angle = *fixed_facing * std::numbers::pi_v<float> / 180;
        s.facing = HorizontalDirection::from(std::sin(angle), std::cos(angle));
        float yaw = fixed_yaw * std::numbers::pi_v<float> / 180;
        float c = std::cos(yaw), t = std::sin(yaw);
        s.camera = {{c, 0, t}, {-.5f * t, .8660254f, .5f * c}};
    }
    s.sequence = frame;
    s.frame = frame;
    s.received_ms = GetTickCount64();
    s.camera_ms = s.received_ms;
    presentation::publish(s);
}
void model(const std::filesystem::path &root, unsigned repetitions, const std::string &scene_id) {
    assets::Installation installed(root);
    auto scene = installed.load(scene_id);
    auto data = std::make_shared<presentation::SceneData>();
    data->generation = data->revision = 1;
    data->metadata = assets::scene_metadata(scene);
    data->mesh = assets::make_mesh(scene.geometry);
    assets::require(repetitions >= 1 && repetitions <= 10, "Invalid GPU stress repetition count");
    for (auto *vertices : {&data->mesh.triangles, &data->mesh.lines, &data->mesh.sides}) {
        auto original = *vertices;
        for (unsigned i = 1; i < repetitions; ++i)
            vertices->insert(vertices->end(), original.begin(), original.end());
    }
    for (auto &row : scene.mechanisms) {
        auto p = row.at("position").get<std::array<float, 3>>();
        data->markers.push_back({{p[0], p[1], p[2]},
                                 row.at("tier_index").is_null() ? -1 : row.at("tier_index").get<int>(),
                                 row.at("kind"),
                                 row.at("label")});
    }
    auto plan = std::make_shared<presentation::PlanData>();
    plan->generation = plan->revision = 1;
    plan->image = installed.plan(scene);
    std::cerr << "Publishing prepared model\n";
    auto &state = presentation::state();
    state.scene.store(data);
    state.plan.store(plan);
    SampleState s;
    s.valid = 1;
    s.main_hud = 1;
    s.tier = 0;
    s.tier_index = 0;
    s.generation = 1;
    s.x = 300;
    s.y = 40;
    s.z = -750;
    if (scene_id != "map01_lv003") {
        s.x = (data->mesh.low.x + data->mesh.high.x) * .5f;
        s.y = (data->mesh.low.y + data->mesh.high.y) * .5f;
        s.z = (data->mesh.low.z + data->mesh.high.z) * .5f;
    }
    if (fixed_facing) {
        // A bounding-box centre can be in midair. Put the stationary turn on a real walkable face.
        assets::Point centre{s.x, s.y, s.z};
        float nearest = std::numeric_limits<float>::max();
        const auto &points = scene.geometry.triangles;
        auto_camera::Terrain terrain(data->mesh.triangles);
        size_t stride = 3 * std::max<size_t>(1, points.size() / 6000);
        for (size_t i = 2; i < points.size(); i += stride) {
            auto p = presentation::mul(
                presentation::add(presentation::add(points[i - 2], points[i - 1]), points[i]), 1.f / 3);
            auto delta = presentation::sub(p, centre);
            float distance = presentation::dot(delta, delta);
            if (distance >= nearest)
                continue;
            // Prefer a representative interior junction to the edge of a large hole.
            for (assets::Point offset : {assets::Point{4, 0, 0}, {-4, 0, 0}, {0, 0, 4}, {0, 0, -4}})
                if (!terrain.below(presentation::add(p, offset), 1.5f, 1.5f))
                    distance += 2000;
            if (!terrain.adjacent_level(p))
                distance += 2000;
            if (distance < nearest) {
                nearest = distance;
                s.x = p.x;
                s.y = p.y;
                s.z = p.z;
            }
        }
    }
    std::strcpy(s.scene, scene_id.c_str());
    std::cerr << "Publishing sample\n";
    state.publish(s);
    state.enabled = true;
    state.diagnostic_background = true;
}
void dx11(HWND hwnd, unsigned width, unsigned height, unsigned frames, bool lifecycle) {
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferCount = 2;
    desc.BufferDesc.Width = width;
    desc.BufferDesc.Height = height;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.OutputWindow = hwnd;
    desc.SampleDesc.Count = 1;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    ComPtr<ID3D11Device> d;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGISwapChain> swap;
    D3D_FEATURE_LEVEL level;
    hr(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                     D3D11_SDK_VERSION, &desc, &swap, &d, &level, &ctx));
    ComPtr<ID3D11Texture2D> back;
    ComPtr<ID3D11RenderTargetView> target;
    hr(swap->GetBuffer(0, IID_PPV_ARGS(&back)));
    hr(d->CreateRenderTargetView(back.Get(), nullptr, &target));
    for (unsigned i = 0; i < frames; ++i) {
        pump();
        sample(i);
        if (lifecycle && i == frames / 3) {
            ctx->ClearState();
            target.Reset();
            back.Reset();
            hr(swap->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0));
            hr(swap->GetBuffer(0, IID_PPV_ARGS(&back)));
            hr(d->CreateRenderTargetView(back.Get(), nullptr, &target));
        }
        float bg[4]{.15f, .2f, .3f, 1};
        ctx->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
        ctx->ClearRenderTargetView(target.Get(), bg);
        if (i == frames / 2)
            presentation::state().diagnostic_capture = true;
        hr(swap->Present(0, 0));
        ComPtr<ID3D11RenderTargetView> restored;
        ctx->OMGetRenderTargets(1, &restored, nullptr);
        assets::require(restored.Get() == target.Get(), "Map changed game render target state");
    }
    presentation::state().enabled = false;
    swap->Present(0, 0);
}
template <class T> T vkfn(PFN_vkGetInstanceProcAddr proc, VkInstance instance, const char *name) {
    auto p = reinterpret_cast<T>(proc(instance, name));
    assets::require(p != nullptr, "Test Vulkan entry unavailable");
    return p;
}
void vulkan(HWND hwnd, unsigned frames) {
    auto module = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    assets::require(module != nullptr, "Vulkan loader unavailable");
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(module, "vkGetInstanceProcAddr"));
    auto create = vkfn<PFN_vkCreateInstance>(gipa, nullptr, "vkCreateInstance");
    const char *extensions[]{"VK_KHR_surface", "VK_KHR_win32_surface"};
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Endfield Map GPU Test";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance_info.pApplicationInfo = &app;
    instance_info.enabledExtensionCount = 2;
    instance_info.ppEnabledExtensionNames = extensions;
    VkInstance instance;
    presentation::vk::check(create(&instance_info, nullptr, &instance));
#define I(name) auto name = vkfn<PFN_##name>(gipa, instance, #name)
    I(vkEnumeratePhysicalDevices);
    I(vkCreateWin32SurfaceKHR);
    I(vkGetPhysicalDeviceQueueFamilyProperties);
    I(vkGetPhysicalDeviceSurfaceSupportKHR);
    I(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    I(vkGetPhysicalDeviceSurfaceFormatsKHR);
    I(vkCreateDevice);
    I(vkDestroySurfaceKHR);
    I(vkDestroyInstance);
    VkWin32SurfaceCreateInfoKHR surface_info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    surface_info.hinstance = GetModuleHandleW(nullptr);
    surface_info.hwnd = hwnd;
    VkSurfaceKHR surface;
    presentation::vk::check(vkCreateWin32SurfaceKHR(instance, &surface_info, nullptr, &surface));
    unsigned count = 0;
    presentation::vk::check(vkEnumeratePhysicalDevices(instance, &count, nullptr));
    std::vector<VkPhysicalDevice> physicals(count);
    presentation::vk::check(vkEnumeratePhysicalDevices(instance, &count, physicals.data()));
    assets::require(count > 0, "No Vulkan device");
    auto physical = physicals[0];
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
    unsigned family = UINT_MAX;
    for (unsigned i = 0; i < count; ++i) {
        VkBool32 supported = 0;
        presentation::vk::check(vkGetPhysicalDeviceSurfaceSupportKHR(physical, i, surface, &supported));
        if (supported && (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
            family = i;
            break;
        }
    }
    assets::require(family != UINT_MAX, "No graphics presentation queue");
    float priority = 1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueFamilyIndex = family;
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    const char *device_extensions[]{"VK_KHR_swapchain"};
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = 1;
    di.ppEnabledExtensionNames = device_extensions;
    VkDevice device;
    presentation::vk::check(vkCreateDevice(physical, &di, nullptr, &device));
    auto gdpa = vkfn<PFN_vkGetDeviceProcAddr>(gipa, instance, "vkGetDeviceProcAddr");
#define D(name)                                                                                              \
    auto name = reinterpret_cast<PFN_##name>(gdpa(device, #name));                                           \
    assets::require(name != nullptr, "Test Vulkan device function unavailable")
    D(vkGetDeviceQueue);
    D(vkCreateSwapchainKHR);
    D(vkGetSwapchainImagesKHR);
    D(vkCreateCommandPool);
    D(vkAllocateCommandBuffers);
    D(vkCreateSemaphore);
    D(vkAcquireNextImageKHR);
    D(vkBeginCommandBuffer);
    D(vkCmdPipelineBarrier);
    D(vkCmdClearColorImage);
    D(vkEndCommandBuffer);
    D(vkQueueSubmit);
    D(vkQueuePresentKHR);
    D(vkQueueWaitIdle);
    D(vkResetCommandPool);
    D(vkDestroySemaphore);
    D(vkDestroyCommandPool);
    D(vkDestroySwapchainKHR);
    D(vkDestroyDevice);
    D(vkCreateFence);
    D(vkDestroyFence);
    D(vkWaitForFences);
    D(vkResetFences);
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    VkSurfaceCapabilitiesKHR caps;
    presentation::vk::check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps));
    presentation::vk::check(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, nullptr));
    std::vector<VkSurfaceFormatKHR> formats(count);
    presentation::vk::check(vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, formats.data()));
    auto format = formats[0];
    for (auto f : formats)
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            format = f;
    VkSwapchainCreateInfoKHR si{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    si.surface = surface;
    si.minImageCount = std::max(3u, caps.minImageCount);
    if (caps.maxImageCount)
        si.minImageCount = std::min(si.minImageCount, caps.maxImageCount);
    si.imageFormat = format.format;
    si.imageColorSpace = format.colorSpace;
    si.imageExtent = caps.currentExtent;
    si.imageArrayLayers = 1;
    si.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    si.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    si.preTransform = caps.currentTransform;
    si.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    si.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    si.clipped = VK_TRUE;
    VkSwapchainKHR swap;
    presentation::vk::check(vkCreateSwapchainKHR(device, &si, nullptr, &swap));
    presentation::vk::check(vkGetSwapchainImagesKHR(device, swap, &count, nullptr));
    std::vector<VkImage> images(count);
    presentation::vk::check(vkGetSwapchainImagesKHR(device, swap, &count, images.data()));
    VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    struct HostFlight {
        VkCommandPool pool = nullptr;
        VkCommandBuffer command = nullptr;
        VkSemaphore acquired = nullptr;
        VkFence fence = nullptr;
    };
    std::array<HostFlight, 3> host_frames;
    for (auto &f : host_frames) {
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.queueFamilyIndex = family;
        presentation::vk::check(vkCreateCommandPool(device, &pi, nullptr, &f.pool));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = f.pool;
        ai.commandBufferCount = 1;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        presentation::vk::check(vkAllocateCommandBuffers(device, &ai, &f.command));
        presentation::vk::check(vkCreateSemaphore(device, &sem, nullptr, &f.acquired));
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        presentation::vk::check(vkCreateFence(device, &fi, nullptr, &f.fence));
    }
    std::vector<VkSemaphore> ready_images(images.size());
    for (auto &ready : ready_images)
        presentation::vk::check(vkCreateSemaphore(device, &sem, nullptr, &ready));
    for (unsigned frame = 0; frame < frames; ++frame) {
        pump();
        sample(frame);
        auto &flight = host_frames[frame % host_frames.size()];
        auto command = flight.command;
        auto pool = flight.pool;
        auto acquired = flight.acquired;
        presentation::vk::check(vkWaitForFences(device, 1, &flight.fence, VK_TRUE, 2000000000));
        presentation::vk::check(vkResetFences(device, 1, &flight.fence));
        unsigned index;
        presentation::vk::check(vkAcquireNextImageKHR(device, swap, 2000000000, acquired, nullptr, &index));
        auto ready = ready_images[index];
        presentation::vk::check(vkResetCommandPool(device, pool, 0));
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        presentation::vk::check(vkBeginCommandBuffer(command, &bi));
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = images[index];
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                             nullptr, 0, nullptr, 1, &barrier);
        VkClearColorValue color{{.15f, .2f, .3f, 1}};
        vkCmdClearColorImage(command, images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1,
                             &barrier.subresourceRange);
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = 0;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
                             0, nullptr, 0, nullptr, 1, &barrier);
        presentation::vk::check(vkEndCommandBuffer(command));
        VkPipelineStageFlags wait = VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &acquired;
        submit.pWaitDstStageMask = &wait;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &ready;
        presentation::vk::check(vkQueueSubmit(queue, 1, &submit, flight.fence));
        if (frame == frames / 2)
            presentation::state().diagnostic_capture = true;
        VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &ready;
        present.swapchainCount = 1;
        present.pSwapchains = &swap;
        present.pImageIndices = &index;
        presentation::vk::check(vkQueuePresentKHR(queue, &present));
    }
    presentation::vk::check(vkQueueWaitIdle(queue));
    presentation::state().enabled = false;
    vkDestroySwapchainKHR(device, swap, nullptr);
    for (auto &flight : host_frames) {
        vkDestroySemaphore(device, flight.acquired, nullptr);
        vkDestroyFence(device, flight.fence, nullptr);
        vkDestroyCommandPool(device, flight.pool, nullptr);
    }
    for (auto ready : ready_images)
        vkDestroySemaphore(device, ready, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroySurfaceKHR(instance, surface, nullptr);
    vkDestroyInstance(instance, nullptr);
#undef D
#undef I
}
} // namespace
int wmain(int argc, wchar_t **argv) {
    try {
        if (argc < 5) {
            std::cerr << "map_gpu_host dx11|vulkan <game root> <output.rgba> <frames> [scale] [geometry "
                         "repetitions] [scene id] [--motion | --lifecycle | --facing <degrees>]\n";
            return 2;
        }
        auto &s = presentation::state();
        std::cerr << "Initial snapshot\n";
        s.read_sample();
        s.diagnostic_background = true;
        const bool lifecycle = argc >= 9 && std::wstring_view(argv[8]) == L"--lifecycle";
        motion = argc >= 9 && std::wstring_view(argv[8]) == L"--motion";
        if (argc >= 9 && std::wstring_view(argv[8]) == L"--facing") {
            assets::require(argc == 10 || (argc == 12 && std::wstring_view(argv[10]) == L"--camera-yaw"),
                            "--facing expects degrees and optional --camera-yaw degrees");
            fixed_facing = std::stof(argv[9]);
            assets::require(std::isfinite(*fixed_facing), "Non-finite facing angle");
            if (argc == 12) {
                fixed_yaw = std::stof(argv[11]);
                assets::require(std::isfinite(fixed_yaw), "Non-finite camera angle");
            }
        }
        if (argc >= 6)
            s.diagnostic_scale = std::stof(argv[5]);
        unsigned width = s.diagnostic_scale > 1 ? 1920 : 1280, height = s.diagnostic_scale > 1 ? 1200 : 720;
        std::cerr << "Installing graphics hooks\n";
        assets::require(presentation::install_graphics(), "Graphics bootstrap failed");
        std::cerr << "Loading real scene\n";
        model(argv[2], argc >= 7 ? std::stoul(argv[6]) : 1,
              argc >= 8 ? assets::utf8(argv[7]) : "map01_lv003");
        std::cerr << "Creating test device\n";
        auto hwnd = window(width, height);
        auto start = std::chrono::steady_clock::now();
        for (unsigned pass = 0; pass < (lifecycle ? 2u : 1u); ++pass) {
            s.enabled = true;
            if (std::wstring_view(argv[1]) == L"vulkan")
                vulkan(hwnd, std::stoul(argv[4]));
            else
                dx11(hwnd, width, height, std::stoul(argv[4]), lifecycle);
        }
        DestroyWindow(hwnd);
        auto image = s.diagnostic_image.load();
        auto error = s.last_error();
        if (!image)
            throw std::runtime_error(error.empty() ? "No captured native frame" : error);
        assets::write_file(argv[3], image->rgba);
        assets::Json info = {
            {"scene", s.scene.load()->metadata.at("scene_id")},
            {"lifecycle", lifecycle},
            {"motion", motion},
            {"navigation_faces", s.scene.load()->metadata.at("faces")},
            {"width", image->width},
            {"height", image->height},
            {"frames", s.drawn_frames.load()},
            {"seen", s.seen_frames.load()},
            {"busy", s.busy_frames.load()},
            {"contention", s.contended_frames.load()},
            {"cpu_p95_ms", s.cpu.percentile(.95)},
            {"gpu_p95_ms", s.gpu.percentile(.95)},
            {"cpu_context_p95_ms", s.cpu_context.percentile(.95)},
            {"cpu_ui_p95_ms", s.cpu_ui.percentile(.95)},
            {"gpu_samples", s.gpu.count.load()},
            {"markers", s.scene.load()->markers.size()},
            {"marker_glyphs",
             {s.marker_glyphs[0].load(), s.marker_glyphs[1].load(), s.marker_glyphs[2].load()}},
            {"marker_labels",
             {s.marker_labels[0].load(), s.marker_labels[1].load(), s.marker_labels[2].load()}},
            {"elapsed_ms",
             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count()},
            {"error", error}};
        if (fixed_facing) {
            info["facing_degrees"] = *fixed_facing;
            info["camera_yaw_degrees"] = fixed_yaw;
        }
        auto path = std::filesystem::path(argv[3]);
        path += L".json";
        auto text = info.dump(2);
        assets::write_file(path,
                           assets::View(reinterpret_cast<const std::uint8_t *>(text.data()), text.size()));
        std::cout << info.dump() << '\n';
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
