#include "presentation/state.hpp"
#include "win32_raii.hpp"
#include <tlhelp32.h>
#include <iostream>
using namespace endfield_map;
unsigned workers() {
    win32::Handle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W e{sizeof(e)};
    unsigned n = 0;
    if (Process32FirstW(snap.h, &e))
        do {
            if (e.th32ParentProcessID == GetCurrentProcessId() &&
                _wcsicmp(e.szExeFile, L"EndfieldMap.exe") == 0)
                ++n;
        } while (Process32NextW(snap.h, &e));
    return n;
}
void wait_scene(SampleState &sample, bool plan) {
    auto start = GetTickCount64();
    while (GetTickCount64() - start < 45000) {
        sample.received_ms = GetTickCount64();
        presentation::publish(sample);
        auto &state = presentation::state();
        auto s = state.scene.load();
        auto p = state.plan.load();
        if (s && s->generation == sample.generation && s->navigation &&
            (!plan || (p && p->generation == sample.generation))) {
            std::cout << sample.scene << ": " << GetTickCount64() - start << " ms, "
                      << s->mesh.triangles.size() / 3 << " triangles\n";
            return;
        }
        Sleep(25);
    }
    throw std::runtime_error("Worker scene timeout: " + presentation::state().last_error());
}
int main() {
    try {
        assets::require(presentation::start(), "Cannot start worker service");
        SampleState s;
        s.valid = 1;
        s.main_hud = 1;
        s.generation = 1;
        s.tier = 0;
        std::strcpy(s.scene, "map01_lv003");
        wait_scene(s, true);
        auto loaded = presentation::state().scene.load();
        assets::require(!loaded->markers.empty(), "Worker lost installed mechanism markers");
        assets::require(loaded->markers.size() == loaded->metadata.at("mechanisms").size(),
                        "Worker presentation markers differ from the asset packet");
        std::cout << "Loaded " << loaded->markers.size() << " authored mechanisms through worker IPC\n";
        assets::require(workers() == 1, "Worker lifetime is not unique");
        s.generation = 2;
        std::strcpy(s.scene, "map02_lv011");
        wait_scene(s, false);
        loaded = presentation::state().scene.load();
        assets::require(loaded->navigation && !loaded->navigation->faces.empty() &&
                            loaded->navigation->triangles.size()==loaded->navigation->owners.size()*3 &&
                            !loaded->navigation->floors.empty(),"Worker lost navigation topology or target floors");
        navigation::Planner nav(*loaded->navigation);
        TrackingTarget destination;
        destination.status=TrackingStatus::tracked;
        std::strcpy(destination.key,"worker-test-target");std::strcpy(destination.scene,"map02_lv011");
        destination.x=-1818.62634f;destination.y=356.4754f;destination.z=-1954.63538f;
        auto route=nav.route({-1890.14f,356.48f,-1939.71f},destination);
        assets::require(route.status==navigation::Status::ready&&!route.segments.empty(),"IPC navigation failed to reach tracked endpoint");
        std::cout<<"Navigation through IPC: "<<route.segments.size()<<" segments, "<<route.distance<<" m\n";
        assets::require(!loaded->connections.empty() &&
                            loaded->connections.size() == loaded->metadata.at("connections").size(),
                        "Worker lost device connections");
        size_t buttons = 0;
        for (const auto &link : loaded->connections)
            buttons += link.buttons.size();
        assets::require(buttons > 0, "Worker lost lift controls");
        std::cout << loaded->connections.size() << " device paths and " << buttons
                  << " buttons through IPC\n";
        s.generation = 3;
        std::strcpy(s.scene, "dung02_cdg010");
        wait_scene(s, false);
        presentation::stop();
        assets::require(workers() == 0, "Worker survived disable");
        assets::require(presentation::start(), "Cannot re-enable native service");
        s.generation = 4;
        std::strcpy(s.scene, "map01_lv003");
        s.received_ms = GetTickCount64();
        presentation::publish(s);
        Sleep(150);
        presentation::stop();
        assets::require(workers() == 0, "Worker survived cancellation during load");
        std::cout << "Scene generations, re-enable and worker cleanup passed\n";
        return 0;
    } catch (const std::exception &e) {
        presentation::stop();
        std::cerr << e.what() << '\n';
        return 1;
    }
}
