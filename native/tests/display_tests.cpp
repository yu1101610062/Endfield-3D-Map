#include "display_protocol.hpp"
#include "map_child.hpp"
#include "presentation/software.hpp"
#include "presentation/dynamic_mesh.hpp"
#include "auto_camera/terrain.hpp"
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
    scene->metadata = {{"scene_id", "fixture"}, {"has_plan", false}, {"navigation_ready", false}};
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
        // Other storeys retain their original color and most of their brightness.
        auto r = (c >> 16) & 255, b = c & 255;
        if (r > 40 && r > 2 * b)
            ++red;
    }
    require(red > 10000, "Depth or channel order is incorrect");
    std::vector<unsigned> unobscured(image.pixels(), image.pixels()+image.width()*image.height());
    auto behind=std::make_shared<auto_camera::FloorPatch>();
    behind->fill.push_back({scene->mesh.triangles[3].position,scene->mesh.triangles[4].position,
                            scene->mesh.triangles[5].position});
    auto set_highlight=[&](std::shared_ptr<const auto_camera::FloorPatch> patch) {
        for(auto *list:initial.draw->CmdLists)
            for(auto &cmd:list->CmdBuffer)
                if(cmd.UserCallback==Ui::map_callback) {
                    auto &pass=*static_cast<DrawPass *>(cmd.UserCallbackData);
                    if(pass.mode==0)pass.floor_patch=patch;
                }
    };
    set_highlight(behind);
    require(cpu.render(initial),"Highlight changes did not invalidate the render cache");
    require(std::equal(unobscured.begin(),unobscured.end(),image.pixels()),
            "A highlighted lower storey painted over nearer geometry");
    auto front=std::make_shared<auto_camera::FloorPatch>();
    front->fill.push_back({scene->mesh.triangles[0].position,scene->mesh.triangles[1].position,
                           scene->mesh.triangles[2].position});
    set_highlight(front);
    require(cpu.render(initial),"Visible highlight was not rendered");
    unsigned tinted=0;
    for(size_t i=0;i<unobscured.size();++i) {
        const auto old=unobscured[i],now=image.pixels()[i];
        if(old==now)continue;
        const auto old_red=(old>>16)&255,new_red=(now>>16)&255;
        if(old_red>40 && old_red>2*(old&255)) {
            ++tinted;
            require(new_red>=old_red*.8f,"Highlight erased the underlying surface color");
        }
    }
    require(tinted>10000,"Visible active floor did not receive a subtle tint");
    require(!cpu.render(initial),"Unchanged floor highlight defeated frame caching");
    for (int i = 0; i < 6; ++i)
        cpu.render(frame());
    require(!cpu.render(frame()), "Static frame was rasterized again");
    if(auto channel=s.navigation_progress.load())
        require(!channel->history.load(), "Display-only scene repeatedly submitted unavailable navigation jobs");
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

void dynamic_ground_test() {
    auto &s = state();
    s.diagnostic_background = true;
    s.diagnostic_overview = true;
    s.enabled = true;
    auto scene = std::make_shared<SceneData>();
    scene->generation = scene->revision = 7;
    scene->metadata = {{"scene_id", "dynamic-fixture"}, {"has_plan", false}};
    auto nav = std::make_shared<navigation::Scene>();
    nav->id = "dynamic-fixture";
    nav->generation = 7;
    assets::SupportPatch patch;
    patch.id = 0xe500000000000123ULL;
    assets::NavigationFace floor;
    floor.count = 4;
    floor.points = {assets::Point{-110, 0, -90}, {110, 0, -90}, {110, 0, 90}, {-110, 0, 90}};
    patch.faces.push_back(floor);
    nav->supports.push_back(patch);
    auto recovered=patch;recovered.id+=1;recovered.provenance={{"navigation_only",true}};
    nav->supports.push_back(recovered);
    scene->navigation = nav;
    s.scene.store(scene);
    mechanisms::Snapshot snapshot;
    snapshot.scene = nav->id;
    snapshot.generation = 7;
    auto empty = compose_scene_visual(scene, &snapshot);
    require(empty->mesh->triangles.empty(), "Unobserved ground must not be drawn");
    s.visual.store(empty);
    SampleState sample;
    sample.valid = sample.main_hud = 1;
    sample.generation = 7;
    sample.y = .1f;
    strcpy_s(sample.scene, "dynamic-fixture");
    Ui ui;
    Software cpu;
    bool expired = false;
    auto frame = [&]() {
        sample.received_ms = GetTickCount64();
        auto observed = std::make_shared<mechanisms::Snapshot>(snapshot);
        observed->received_ms = expired ? sample.received_ms - 7000 : sample.received_ms;
        s.mechanisms.store(observed);
        s.publish(sample);
        return ui.frame(1280, 720, {});
    };
    cpu.render(frame());
    snapshot.devices.push_back({patch.id, mechanisms::Availability::open});
    snapshot.devices.push_back({recovered.id, mechanisms::Availability::open});
    auto active = compose_scene_visual(scene, &snapshot, empty);
    require(active->mesh->triangles.size() == 6 && active->support_faces == 1 &&
                !active->mesh->sides.empty(), "Active ground must have a visible surface and boundary");
    snapshot.received_ms++;
    require(compose_scene_visual(scene, &snapshot, active) == active,
            "Repeated observations rebuilt the display/camera mesh");
    auto_camera::Terrain terrain(active->mesh->triangles);
    require(bool(terrain.below({0, .1f, 0}, 1.5f, 1.5f)),
            "Dynamic ground was not available to the camera terrain index");
    s.visual.store(active);
    auto visible = frame();
    require(visible.mesh == active->mesh && cpu.render(visible),
            "Dynamic-only scene did not invalidate raster cache");
    std::vector<unsigned> pixels(cpu.surface().pixels(), cpu.surface().pixels() +
                                 cpu.surface().width() * cpu.surface().height());
    expired = true;
    auto stale = frame();
    require(stale.mesh == empty->mesh && cpu.render(stale), "Stalled observations retained visible ground");
    expired = false;
    require(frame().mesh == active->mesh && cpu.render(frame()), "Fresh observations did not restore ground");
    snapshot.devices.front().availability = mechanisms::Availability::closed;
    auto closed = compose_scene_visual(scene, &snapshot, active);
    s.visual.store(closed);
    require(closed->mesh == empty->mesh && cpu.render(frame()), "Unloaded ground was retained by raster cache");
    size_t changed = 0;
    for (size_t i = 0; i < pixels.size(); ++i)
        changed += pixels[i] != cpu.surface().pixels()[i];
    require(changed > 10000, "Dynamic ground did not reach visible pixels");
    snapshot.devices.front().availability = mechanisms::Availability::unknown;
    require(compose_scene_visual(scene, &snapshot, closed) == closed, "Unknown state invented ground");
    snapshot.devices.front().availability = mechanisms::Availability::open;
    snapshot.devices.push_back({patch.id, mechanisms::Availability::closed});
    const auto conflicting=compose_scene_visual(scene,&snapshot);
    require(!std::binary_search(conflicting->active_supports.begin(),conflicting->active_supports.end(),patch.id) &&
                conflicting->mesh->triangles.empty(),"Conflicting observations drew ground");
    snapshot.devices.pop_back();
    snapshot.stale = true;
    require(compose_scene_visual(scene, &snapshot)->active_supports.empty(), "Expired observations drew ground");
    snapshot.stale = false;
    snapshot.generation++;
    require(compose_scene_visual(scene, &snapshot)->active_supports.empty(), "Wrong scene generation drew ground");
    snapshot.generation--;
    snapshot.scene = "other-map";
    require(compose_scene_visual(scene, &snapshot)->active_supports.empty(), "Wrong map drew ground");
    sample.generation++;
    auto loading = frame();
    require(!loading.scene && !loading.mesh, "Previous scene's dynamic mesh survived transition");
    s.visual.store({});
    s.mechanisms.store({});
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
    q.resources.push_back({"fixture", 0x100000055ULL});
    q.navigation.push_back({"fixture_world",0x100000077ULL});
    shared->requests.send(q);
    auto next = shared->requests.receive().get<display::Queries>();
    require(next.devices[0].id == 42 && next.variables[0].int_key == 17 &&
                next.resources[0].logic_id == 0x100000055ULL && next.navigation==q.navigation && !shared->requests.busy(),
            "Query roundtrip failed");
    display::Batch batch;
    batch.revision = 7;
    auto &row = batch.devices.emplace_back();
    row.id = 42;
    row.server_state = 0;
    row.entity_loaded = false;
    row.sampled_ms = 123;
    batch.resource_first = 9;
    auto &resource = batch.resources.emplace_back();
    resource.request = q.resources[0];
    resource.loaded = false;
    resource.script_enabled = true;
    resource.script_registered = true;
    resource.sampled_ms = 123;
    batch.navigation_first = 5;
    batch.navigation.push_back({q.navigation[0],std::string("1099511627777_2_9_77"),123,"getter",{}});
    shared->observations.send(batch.encode());
    auto response = shared->observations.receive();
    auto reading = response.at("devices").at(0).get<mechanisms::Observation>();
    auto resource_reading = response.at("resources").at(0).get<mechanisms::ResourceObservation>();
    const auto navigation_reading=response.at("navigation").at(0).get<navchunks::Observation>();
    require(response.at("navigation_first")==5 && navigation_reading.request==q.navigation[0] &&
            navigation_reading.protocol==batch.navigation[0].protocol,"Navigation protocol lost precision or buckets in IPC");
    require(response.at("resource_first") == 9 && resource_reading.request.logic_id == 0x100000055ULL &&
                resource_reading.loaded == false && resource_reading.script_enabled == true &&
                !resource_reading.scene_matches && resource_reading.sampled_ms == 123,
            "Dynamic loading state lost unknown/residency distinctions in IPC");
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
        dynamic_ground_test();
        desktop_test(argc == 2 && std::string_view(argv[1]) == "--resources");
        std::cout << "CPU raster, cache, IPC, external process and cleanup passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
