#include "display_protocol.hpp"
#include "map_child.hpp"
#include "presentation/software.hpp"
#include <iostream>

using namespace endfield_map;
using assets::require;
using namespace presentation;

void raster() {
    auto &s = state();
    s.diagnostic_background = true;
    s.enabled = true;
    s.diagnostic_overview = true;
    auto scene = std::make_shared<SceneData>();
    scene->generation = scene->revision = 1;
    scene->metadata = {{"scene_id", "fixture"}, {"has_plan", false}};
    auto basis = iso_basis({});
    for (float z : {10.f, -10.f}) {
        // A nearer red surface must survive the later blue surface.
        auto p = mul(basis.forward, z);
        for (auto xy : {std::pair{-160, -130}, {160, -130}, {0, 160}})
            scene->mesh.triangles.push_back(
                {add(p, add(mul(basis.right, float(xy.first)), mul(basis.up, float(xy.second)))),
                 z > 0 ? 0xff0000ffu : 0xffff0000u});
    }
    s.scene.store(scene);
    SampleState sample;
    sample.valid = 1;
    sample.generation = 1;
    sample.main_hud = 1;
    strcpy_s(sample.scene, "fixture");
    Ui ui;
    Software cpu;
    auto frame = [&]() {
        sample.received_ms = GetTickCount64();
        s.publish(sample);
        return ui.frame(1280, 720, {});
    };
    auto initial = frame();
    require(initial.visible && cpu.render(initial), "First CPU frame missing");
    auto &image = cpu.surface();
    require(image.width() == 900 && image.height() == 610, "Map must use a window-sized DIB");
    // Exercise the real Win32 upload on a hidden top-level window.
    auto window = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE, L"STATIC", L"Map upload test", WS_POPUP,
                                  0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    require(window != nullptr, "Could not create layered window");
    POINT origin{};
    SIZE size{image.width(), image.height()};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    auto uploaded =
        UpdateLayeredWindow(window, nullptr, &origin, &size, image.dc(), &origin, 0, &blend, ULW_ALPHA);
    DestroyWindow(window);
    require(uploaded != FALSE, "Layered window upload failed");
    unsigned red = 0;
    for (int i = 0; i < image.width() * image.height(); ++i) {
        auto c = image.pixels()[i], a = c >> 24;
        require((c & 255) <= a && ((c >> 8) & 255) <= a && ((c >> 16) & 255) <= a, "Not premultiplied BGRA");
        // The main-floor highlight desaturates elevated geometry.
        auto r = (c >> 16) & 255, b = c & 255;
        if (r > 40 && r > 2 * b)
            ++red;
    }
    require(red > 10000, "Depth or channel order is incorrect");
    for (int i = 0; i < 6; ++i)
        cpu.render(frame());
    require(!cpu.render(frame()), "Static frame was rasterized again");
    auto lock = initial.button;
    Input pointer{{LONG(lock.x + 8), LONG(lock.y + 8)}, true, true};
    auto interact = [&]() {
        sample.received_ms = GetTickCount64();
        s.publish(sample);
        return ui.frame(1280, 720, pointer);
    };
    interact();
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    interact();
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    auto unlocked = interact();
    require(!unlocked.locked, "Unlock button did not receive desktop input");
    pointer.mouse = {LONG(unlocked.rect.x + 20), LONG(unlocked.rect.y + 15)};
    pointer.wheel = 1;
    interact();
    pointer.wheel = 0;
    auto larger = interact();
    require(larger.rect.w > unlocked.rect.w && cpu.render(larger), "Wheel resize failed");
    sample.main_hud = 0;
    require(!frame().visible, "Menu did not hide the map");
    sample.main_hud = 1;
    sample.x = 18;
    require(cpu.render(frame()), "Movement did not invalidate the cache");
    sample.generation = 2;
    auto loading = frame();
    require(!loading.scene && cpu.render(loading), "Stale scene survived generation change");
    s.scene.store({});
    s.enabled = false;
}

void channel_test() {
    auto shared = std::make_unique<display::Shared>();
    SampleState sample, copy;
    sample.x = 23;
    sample.valid = 1;
    shared->publish(sample);
    require(shared->read(copy) && copy.x == 23, "Position handoff failed");
    InterlockedIncrement(&shared->sequence);
    require(!shared->read(copy), "Torn sample accepted");
    display::Queries q;
    q.scene = "fixture";
    q.generation = 4;
    q.revision = 7;
    q.devices.push_back({42, "switch", "test"});
    q.variables.push_back({"fixture", 17, "", ""});
    shared->requests.send(q);
    auto next = shared->requests.receive().get<display::Queries>();
    require(next.devices[0].id == 42 && next.variables[0].int_key == 17 && !shared->requests.busy(),
            "Query roundtrip failed");
    display::Batch batch;
    batch.revision = 7;
    auto &row = batch.devices.emplace_back();
    row.id = 42;
    row.server_state = 0;
    row.entity_loaded = false;
    row.sampled_ms = 123;
    shared->observations.send(batch.encode());
    auto response = shared->observations.receive();
    auto reading = response.at("devices").at(0).get<mechanisms::Observation>();
    require(reading.id == 42 && reading.server_state == 0 && reading.entity_loaded == false &&
                !reading.entity_released && reading.sampled_ms == 123,
            "Unknown device state was lost");
}

void desktop_test(bool resources) {
    auto folder = std::filesystem::temp_directory_path() /
                  (L"EndfieldMapTest-" + std::to_wstring(GetCurrentProcessId()));
    SetEnvironmentVariableW(L"LOCALAPPDATA", folder.c_str());
    win32::Handle process;
    {
        win32::Child<display::Shared> child(L"--display", GetCurrentProcessId(), display::magic,
                                            display::version, false);
        auto &link = *child.shared;
        const auto started = GetTickCount64();
        while (!InterlockedCompareExchange(&link.ready, 0, 0)) {
            require(WaitForSingleObject(child.process.h, 25) == WAIT_TIMEOUT &&
                        GetTickCount64() - started < 10000,
                    "External window process failed to start");
        }
        SampleState sample;
        sample.valid = 1;
        sample.generation = 1;
        sample.tier = 0;
        sample.main_hud = 0;
        strcpy_s(sample.scene, "map01_lv003");
        if (resources) {
            do {
                sample.received_ms = GetTickCount64();
                link.publish(sample);
                require(WaitForSingleObject(child.process.h, 40) == WAIT_TIMEOUT &&
                            GetTickCount64() - started < 60000,
                        "No mechanism query plan from external map");
            } while (!link.requests.busy());
            auto query = link.requests.receive().get<display::Queries>();
            require(query.scene == sample.scene && query.generation == 1 && query.revision,
                    "Wrong scene handoff");
            std::cout << "External display loaded " << query.scene << ", " << query.devices.size()
                      << " devices, " << query.inspection.size() << " inspectable, " << query.variables.size()
                      << " variables\n";
            display::Batch batch;
            batch.revision = query.revision;
            for (auto &d : query.devices) {
                auto &o = batch.devices.emplace_back();
                o.id = d.id;
                o.sampled_ms = GetTickCount64();
            }
            link.observations.send(batch.encode());
            while (link.observations.busy())
                require(WaitForSingleObject(child.process.h, 50) == WAIT_TIMEOUT &&
                            GetTickCount64() - started < 65000,
                        "Display did not consume observations");
        }
        require(!InterlockedCompareExchange(&link.frames, 0, 0), "Hidden display rasterized a frame");
        process = std::move(child.process);
        InterlockedExchange(&link.stop, 1);
        SetEvent(child.command.h);
        DWORD code = 1;
        require(WaitForSingleObject(process.h, 5000) == WAIT_OBJECT_0 &&
                    GetExitCodeProcess(process.h, &code) && code == 0,
                "External window did not exit cleanly");
    }
    auto diagnostics =
        folder / L"Endfield3DMap" / (L"navigation-" + std::to_wstring(GetCurrentProcessId()) + L".json");
    std::filesystem::remove(diagnostics);
    std::filesystem::remove(diagnostics.parent_path());
    std::filesystem::remove(folder);
}
int main(int argc, char **argv) {
    try {
        channel_test();
        raster();
        desktop_test(argc == 2 && std::string_view(argv[1]) == "--resources");
        std::cout << "CPU raster, cache, IPC, external process and cleanup passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
