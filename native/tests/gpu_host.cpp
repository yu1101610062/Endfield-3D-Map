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
#include <sstream>

using namespace endfield_map;
using Microsoft::WRL::ComPtr;
namespace {
bool motion = false;
bool stacked = false;
std::uint64_t device_id = 0;
float vertical_speed = 0;
std::optional<float> fixed_facing;
float fixed_yaw = 0;
assets::Point motion_origin{};
assets::Json navigation_request;
bool navigation_progress_only = false;
bool navigation_follow = false;
unsigned follow_frames = 0;
std::uint64_t follow_queries = 0;
std::optional<SampleState> follow_base;
assets::Point follow_anchor{};
float follow_original_distance = 0;
struct RecordedPoint {
    unsigned frame;
    assets::Point position;
};
std::vector<RecordedPoint> recording;
void read_recording(const std::filesystem::path &file) {
    std::ifstream input(file);
    std::string line;
    assets::require(std::getline(input, line) && line == "frame,x,y,z", "Expected 60 Hz frame,x,y,z CSV");
    while (std::getline(input, line)) {
        std::replace(line.begin(), line.end(), ',', ' ');
        std::istringstream row(line);
        RecordedPoint r{};
        auto &p = r.position;
        assets::require((row >> r.frame >> p.x >> p.y >> p.z) && (row >> std::ws).eof() &&
                            std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
                            (recording.empty() || r.frame > recording.back().frame),
                        "Invalid or unordered recording");
        recording.push_back(r);
    }
    assets::require(!recording.empty(), "Empty recording");
}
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
    if (!recording.empty()) {
        const auto &r = recording[std::min<size_t>(frame, recording.size() - 1)];
        s.game_time = r.frame / 60.;
        s.x = r.position.x;
        s.y = r.position.y;
        s.z = r.position.z;
        Sleep(12);
    }
    if (stacked || device_id || !navigation_request.is_null())
        Sleep(8);
    if (navigation_follow) {
        auto &state=presentation::state();
        if (!follow_base) {
            auto route=state.diagnostic_route.load();
            if(route && route->status==navigation::Status::ready && !route->updating) {
                assets::require(route->segments.size()>4,"Follow fixture needs a nontrivial route");
                follow_base=s; follow_original_distance=route->distance;
                auto index=route->segments.size()/4;
                while(index+1<route->segments.size() && route->segments[index].action!=navigation::Action::walk) ++index;
                const auto &segment=route->segments[index];
                follow_anchor=presentation::mul(presentation::add(segment.a,segment.b),.5f);
                follow_anchor.y+=.1f;
                auto channel=state.navigation_progress.load();
                auto progress=channel?channel->latest.load():nullptr;
                assets::require(bool(progress),"Follow fixture needs query diagnostics");
                follow_queries=progress->queries;
            }
        }
        if(follow_base) {
            s=*follow_base; ++follow_frames;
            if(follow_frames<=30) {s.valid=0; s.target={};}
            else if(follow_frames<=60) s.main_hud=0;
            else {s.main_hud=1; s.x=follow_anchor.x; s.y=follow_anchor.y; s.z=follow_anchor.z;}
        }
    }
    if (vertical_speed) {
        // Pace this diagnostic so the background planner sees elapsed time
        // and the render thread can settle before the midpoint capture.
        static ULONGLONG start = 0;
        if (!frame) {
            start = GetTickCount64();
            motion_origin.y = s.y;
        }
        Sleep(12);
        s.y = motion_origin.y + vertical_speed * float(GetTickCount64() - start) / 1000.f;
    }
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
    data->surfaces = traversal::load_window(win32::self_path().parent_path() / L"traversal.bin", data->metadata);
    data->connections = scene.connections;
    data->mesh = assets::make_mesh(scene.geometry);
    if(!navigation_request.is_null()) {
        auto nav=std::make_shared<navigation::Scene>();nav->id=scene.id;nav->generation=nav->revision=1;
        nav->faces=assets::navigation_faces(scene.geometry);nav->triangles=scene.geometry.triangles;
        nav->owners=scene.geometry.triangle_faces;nav->connections=scene.connections;nav->floors=scene.floor_regions;
        nav->surfaces=data->surfaces;data->navigation=std::move(nav);
    }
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
    if (state.diagnostic_overview) {
        assets::require(!data->connections.empty(), "No paths for the overview test");
        auto low = data->connections.front().points.front(), high = low;
        for (auto &link : data->connections) {
            for (auto p : link.points) {
                low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
                high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
            }
        }
        s.x = (low.x + high.x) * .5f;
        s.y = (low.y + high.y) * .5f;
        s.z = (low.z + high.z) * .5f;
    } else if (device_id) {
        auto found = std::find_if(data->connections.begin(), data->connections.end(),
                                  [](const auto &link) { return link.source == device_id; });
        assets::require(found != data->connections.end(), "Device not found in this scene");
        auto p = found->buttons.empty() ? found->points.front() : found->buttons.front().position;
        s.x = p.x + 2;
        s.y = p.y;
        s.z = p.z + 2;
    } else if (fixed_facing) {
        // A bounding-box centre can be in midair. Put the stationary turn on a real walkable face.
        assets::Point centre{s.x, s.y, s.z};
        float nearest = std::numeric_limits<float>::max();
        int best_layers = 0;
        const auto &points = scene.geometry.triangles;
        auto_camera::Terrain terrain(data->mesh.triangles);
        size_t stride = 3 * std::max<size_t>(1, points.size() / 6000);
        for (size_t i = 2; i < points.size(); i += stride) {
            auto p = presentation::mul(
                presentation::add(presentation::add(points[i - 2], points[i - 1]), points[i]), 1.f / 3);
            auto delta = presentation::sub(p, centre);
            float distance = presentation::dot(delta, delta);
            if (stacked) {
                int layers = 0;
                for (auto hit : terrain.floor_column(p).crossings)
                    if (std::abs(hit.y - p.y) <= 24 && std::abs(hit.y - p.y) >= 1.6f)
                        ++layers;
                if (layers < best_layers)
                    continue;
                if (layers > best_layers) {
                    best_layers = layers;
                    nearest = std::numeric_limits<float>::max();
                }
            }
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
        if (stacked) {
            assets::require(best_layers >= 2, "No multi-storey crossing in the sampled mesh");
            std::cerr << "Storeys within 24 m of sample: " << best_layers + 1 << "\n";
        }
    }
    std::strcpy(s.scene, scene_id.c_str());
    if(!navigation_request.is_null()) {
        auto p=navigation_request.at("player").get<std::array<float,3>>();s.x=p[0];s.y=p[1];s.z=p[2];
        const auto &t=navigation_request.at("target");p=t.at("position").get<std::array<float,3>>();
        s.target.status=TrackingStatus::tracked;s.target.x=p[0];s.target.y=p[1];s.target.z=p[2];
        s.target.custom=t.value("custom",false);s.target.tier=t.value("tier",-1);s.target.tier_index=t.value("tier_index",-1);
        std::strcpy(s.target.scene,scene_id.c_str());std::strcpy(s.target.key,"gpu-navigation-fixture");
        fixed_facing=45.f;
    }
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
                         "repetitions] [scene id] [--motion | --stacked | --overview | --device <id> | "
                         "--vertical <m/s> | --lifecycle | --traversal <csv> | --facing "
                         "<degrees>]\n";
            return 2;
        }
        auto &s = presentation::state();
        std::cerr << "Initial snapshot\n";
        s.read_sample();
        s.diagnostic_background = true;
        const bool lifecycle = argc >= 9 && std::wstring_view(argv[8]) == L"--lifecycle";
        motion = argc >= 9 && std::wstring_view(argv[8]) == L"--motion";
        stacked = argc >= 9 && std::wstring_view(argv[8]) == L"--stacked";
        if (argc >= 9 && std::wstring_view(argv[8]) == L"--traversal") {
            assets::require(argc == 10, "--traversal expects a CSV file");
            read_recording(argv[9]);
            s.diagnostic_replay = true;
            fixed_facing = 45.f;
        }
        s.diagnostic_overview = argc >= 9 && std::wstring_view(argv[8]) == L"--overview";
        if(argc>=9&&(std::wstring_view(argv[8])==L"--navigation" || std::wstring_view(argv[8])==L"--navigation-progress" || std::wstring_view(argv[8])==L"--navigation-follow")) {
            assets::require(argc==10,"--navigation expects a request JSON");
            navigation_request=assets::Json::parse(assets::read_file(argv[9]));
            navigation_progress_only=std::wstring_view(argv[8])==L"--navigation-progress";
            navigation_follow=std::wstring_view(argv[8])==L"--navigation-follow";
        }
        if (s.diagnostic_overview)
            fixed_facing = 45.f;
        if (argc >= 9 && std::wstring_view(argv[8]) == L"--device") {
            assets::require(argc == 10, "--device expects a source entity id");
            device_id = std::stoull(argv[9]);
            fixed_facing = 45.f;
        }
        if (stacked)
            fixed_facing = 45.f;
        if (argc >= 9 && std::wstring_view(argv[8]) == L"--vertical") {
            assets::require(argc == 10, "--vertical expects a signed speed in m/s");
            vertical_speed = std::stof(argv[9]);
            assets::require(std::isfinite(vertical_speed) && vertical_speed != 0, "Invalid vertical speed");
            fixed_facing = 0.f;
        }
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
            {"vertical_speed", vertical_speed},
            {"navigation_faces", s.scene.load()->metadata.at("faces")},
            {"connections", s.scene.load()->connections.size()},
            {"drawn_connections", {s.drawn_connections[0].load(), s.drawn_connections[1].load()}},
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
        if (s.diagnostic_replay) {
            auto path = s.diagnostic_crossing.load();
            assets::require(bool(path), "Replay did not reach the map UI");
            auto &report = info["traversal"];
            report["collision_window"] = bool(s.scene.load()->surfaces);
            report["nearby_container"] = s.diagnostic_nearby.load();
            report["suggest_previous_crossing"] = s.diagnostic_suggestion.load();
            if (auto assist = s.diagnostic_assist.load()) {
                auto a = assist->cap, b = assist->landing;
                report["candidate_cap"] = {a.x, a.y, a.z};
                report["candidate_landing"] = {b.x, b.y, b.z};
                report["air_wall_segments"] = s.scene.load()->surfaces->walls.size();
                report["check_walls"] = assist->needs_check;
                for (auto jump : {assist->first, assist->second})
                    report["jumps"].push_back({{"gait", jump.gait == traversal::Gait::sprint ? "sprint" : "run"},
                                                {"distance", jump.distance}, {"estimated_reach", jump.reach},
                                                {"air_seconds", jump.seconds}});
            }
            report["contacts"] = assets::Json::array();
            for (unsigned i = 0; i < path->count; ++i) {
                auto [p, support, ms] = path->contacts[i];
                constexpr const char *names[] = {"unknown", "unmatched", "surface", "container", "mushroom"};
                report["contacts"].push_back({{"xyz", {p.x, p.y, p.z}}, {"detected_ms", ms},
                                              {"support", names[static_cast<unsigned>(support)]}});
            }
        }
        if(!navigation_request.is_null()) {
            if(auto channel=s.navigation_progress.load()) if(auto p=channel->latest.load()) info["planning"]=navigation::progress_json(*p);
            auto r=s.diagnostic_route.load();
            assets::require(bool(r) || (navigation_progress_only && info.contains("planning")),"No navigation result/progress reached the UI");
            if(r) info["route"]={{"status",int(r->status)},{"selected",r->selected},{"candidates",r->candidates.size()},
                {"segments",r->segments.size()},{"drawn_segments",s.drawn_route_segments.load()},
                {"distance",r->distance},{"needs_check",r->needs_check},{"error",r->error}};
            if(navigation_follow) {
                assets::require(follow_frames>90 && r && r->status==navigation::Status::ready && !r->updating,
                    "Route did not survive actor/menu hiding and progress along corridor");
                assets::require(info.at("planning").at("queries")==follow_queries &&
                    info.at("planning").at("follow_updates").get<std::uint64_t>()>0,
                    "Following through hidden frames triggered unnecessary replanning");
                assets::require(r->distance<follow_original_distance && s.drawn_route_segments.load()>0,
                    "Remaining route was not trimmed and drawn");
                info["following"]={{"frames",follow_frames},{"initial_distance",follow_original_distance},
                    {"queries_before",follow_queries},{"menu_and_invalid_frames",60}};
            }
        }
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
