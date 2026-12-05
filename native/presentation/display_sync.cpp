#include "desktop.hpp"
#include "display_protocol.hpp"
#include "software.hpp"
#include "dynamic_mesh.hpp"
#include "mechanisms/effect_state.hpp"

namespace endfield_map::presentation {
namespace {
using namespace mechanisms;
// Fallback only: copy the top-left minimap from the foreground game client.
// No swapchain access and no full-desktop capture. A failed read leaves the
// visual estimate to expire through the same freshness gate as before.
struct Minimap {
    Surface buffer;
    ULONGLONG next = 0;
    void capture(DWORD game_pid) {
        const auto now = GetTickCount64();
        if (!state().needs_roi || now < next)
            return;
        next = now + 250;
        auto sample = state().read_sample();
        auto window = GetForegroundWindow();
        DWORD pid = 0;
        RECT client{};
        if (!window || !GetWindowThreadProcessId(window, &pid) || pid != game_pid || !sample.valid ||
            sample.tier >= 0 || !sample.main_hud || now - sample.received_ms > 700 ||
            !GetClientRect(window, &client) || client.bottom < 330)
            return;
        int w = std::min(int(client.right), MulDiv(client.bottom, 480, 1440));
        int h = MulDiv(client.bottom, 430, 1440);
        if (w < 110)
            return;
        buffer.resize(480, 430);
        auto dc = GetDC(window);
        if (!dc)
            return;
        SetStretchBltMode(buffer.dc(), COLORONCOLOR);
        auto ok = StretchBlt(buffer.dc(), 0, 0, 480, 430, dc, 0, 0, w, h, SRCCOPY);
        ReleaseDC(window, dc);
        if (!ok)
            return;
        GdiFlush();
        auto frame = std::make_shared<RoiFrame>();
        frame->sample = sample;
        frame->captured_ms = now;
        frame->image = {480, 430, assets::Bytes(480 * 430 * 4)};
        for (int i = 0; i < 480 * 430; ++i) {
            unsigned c = buffer.pixels()[i];
            auto *p = frame->image.rgba.data() + 4 * i;
            p[0] = std::uint8_t(c >> 16);
            p[1] = std::uint8_t(c >> 8);
            p[2] = std::uint8_t(c);
            p[3] = 255;
        }
        publish_roi(frame);
    }
};
struct Observations {
    std::shared_ptr<const SceneData> scene;
    std::vector<Observation> rows, inspection;
    std::vector<MapVarObservation> variables;
    std::vector<ResourceObservation> resources;
    std::vector<navchunks::Observation> navigation;
    navchunks::Selection last_navigation_sweep;
    bool have_navigation_sweep = false;
    Observation player;
    bool sent = false;
    void compose() {
        auto &s = state();
        const auto &plan = *scene->mechanism_queries;
        const auto now = GetTickCount64();
        auto previous = s.mechanisms.load();
        auto base = interpret(plan, rows, now);
        auto supports = with_support_states(*base, scene->support_queries, variables, now, nullptr, resources);
        auto full = std::make_shared<std::vector<Observation>>(rows);
        full->insert(full->end(), inspection.begin(), inspection.end());
        if (!plan.manual_transports.empty())
            full->push_back(player);
        auto access = with_access_states(*supports, plan, *full, now);
        auto transports = with_manual_transport_states(*access, plan, *full, now);
        auto snapshot = with_effect_states(*transports, plan, *full, variables, now, previous.get());
        s.mechanisms.store(snapshot);
        s.visual.store(compose_scene_visual(scene, snapshot.get(), s.visual.load()));
        s.mechanism_observations.store(full);
        s.map_var_observations.store(std::make_shared<const std::vector<MapVarObservation>>(variables));
        s.resource_observations.store(std::make_shared<const std::vector<ResourceObservation>>(resources));
    }
    void update(display::Shared &link) {
        auto &s = state();
        auto loaded = s.scene.load();
        if (scene != loaded) {
            auto previous_navigation = std::move(navigation);
            auto previous_sweep = std::move(last_navigation_sweep);
            const bool preserve_navigation = scene && loaded && scene->generation == loaded->generation &&
                scene->metadata.at("scene_id") == loaded->metadata.at("scene_id") &&
                scene->metadata.value("navigation_requests",assets::Json::array()) ==
                    loaded->metadata.value("navigation_requests",assets::Json::array());
            const bool had_sweep = have_navigation_sweep;
            *this = {};
            scene = loaded;
            if (preserve_navigation) {
                navigation = std::move(previous_navigation);
                last_navigation_sweep = std::move(previous_sweep);
                have_navigation_sweep = had_sweep;
            } else s.navigation_chunks.store({});
            s.visual.store({});
            s.mechanisms.store({});
            s.mechanism_observations.store({});
            s.map_var_observations.store({});
            s.resource_observations.store({});
            if (scene) {
                rows.resize(scene->mechanism_queries->requests.size());
                inspection.resize(scene->mechanism_queries->inspection_requests.size());
                variables.resize(scene->support_queries.requests.size());
                resources.resize(scene->support_queries.resources.size());
                navigation.resize(scene->metadata.value("navigation_requests",assets::Json::array()).size());
                compose();
            }
        }
        auto batch = link.observations.receive();
        if (!scene)
            return;
        const auto &plan = *scene->mechanism_queries;
        if (!sent && !link.requests.busy()) {
            link.requests.send(display::Queries{plan.scene, plan.generation, scene->revision, plan.requests,
                                                plan.inspection_requests, scene->support_queries.requests, scene->support_queries.resources,
                                                !plan.manual_transports.empty(),
                                                scene->metadata.value("navigation_requests",std::vector<navchunks::Request>{})});
            sent = true;
        }
        if (batch.is_null() || batch.at("revision") != scene->revision)
            return;
        bool complete = false;
        auto apply = [&](size_t first, const auto &items, auto &destination, const auto &requests,
                         auto matches) {
            if (items.empty())
                return;
            if (first >= destination.size() || items.size() > destination.size() - first)
                throw std::runtime_error("Invalid observation range");
            for (const auto &item : items) {
                auto &row = destination[first];
                item.get_to(row);
                if (!matches(row, requests[first]))
                    row = {};
                ++first;
            }
            complete |= first == destination.size();
        };
        auto same_device = [](const auto &row, const auto &request) { return row.id == request.id; };
        apply(batch.at("first"), batch.at("devices"), rows, plan.requests, same_device);
        apply(batch.at("inspection_first"), batch.at("inspection"), inspection, plan.inspection_requests,
              same_device);
        apply(batch.at("variable_first"), batch.at("variables"), variables, scene->support_queries.requests,
              [](const auto &row, const auto &request) {
                  return map_var_key(row.request) == map_var_key(request);
              });
        apply(batch.at("resource_first"), batch.at("resources"), resources, scene->support_queries.resources,
              [](const auto &row, const auto &request) {
                  return resource_key(row.request) == resource_key(request);
              });
        if (!batch.at("player").is_null())
            batch.at("player").get_to(player);
        const auto navigation_requests = scene->metadata.value("navigation_requests",std::vector<navchunks::Request>{});
        if (batch.contains("navigation") && !batch.at("navigation").empty()) {
            const auto first = batch.at("navigation_first").get<size_t>();
            apply(first, batch.at("navigation"), navigation, navigation_requests,
                [](const auto &row, const auto &request) { return row.request == request; });
            if (first + batch.at("navigation").size() == navigation.size()) {
                auto snapshot = std::make_shared<navchunks::Snapshot>();
                snapshot->scene = plan.scene; snapshot->generation = plan.generation;
                snapshot->observations = navigation;
                for (const auto &row : navigation)
                    // Every entry has been refreshed in this complete sweep.
                    // A fixed age cutoff can expire its first entries on a
                    // slow game frame rate and cause endless partial reloads.
                    if (row.protocol)
                        snapshot->selection.emplace(row.request.tile_id,*row.protocol);
                // Require two agreeing complete sweeps to avoid publishing a
                // mixed set while a scene-state transition is still in flight.
                if (have_navigation_sweep && snapshot->selection == last_navigation_sweep)
                    s.navigation_chunks.store(snapshot);
                last_navigation_sweep = snapshot->selection;
                have_navigation_sweep = true;
            }
        }
        if (complete || (rows.empty() && inspection.empty() && variables.empty() && resources.empty()))
            compose();
    }
};
} // namespace
void synchronize(std::stop_token stop, display::Shared &link) {
    Observations observations;
    std::optional<Minimap> minimap;
    while (!stop.stop_requested()) {
        try {
            observations.update(link);
            write_navigation_diagnostics(link.owner_pid);
            if (state().needs_roi) {
                if (!minimap)
                    minimap.emplace();
                minimap->capture(link.owner_pid);
            }
        } catch (const std::exception &error) {
            state().fail(error.what());
        }
        Sleep(35);
    }
}
} // namespace endfield_map::presentation
