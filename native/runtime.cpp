#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <sddl.h>
#include "MinHook.h"
#include "il2cpp_reader.hpp"
#include "runtime_control.hpp"
#include "presentation/state.hpp"
#include "presentation/graphics.hpp"
#include "launch_cooldown.hpp"
#include "mechanisms/interaction_json.hpp"
#include "mechanisms/effect_state.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <exception>
#include <fstream>
#include <mutex>
#include <string>

namespace {
using endfield_map::Control;
using endfield_map::RuntimeState;
endfield_map::Reader reader;
Control* control = nullptr;
HANDLE control_mapping = nullptr;
std::atomic<bool> sampling{false};
std::atomic<std::uint64_t> sample_count{0};
std::mutex sampler_lock;
bool track_camera = false; // under sampler_lock
using ExecuteTasks = void (*)(const void* method);
ExecuteTasks original_execute = nullptr;
using RuntimeInvoke = void* (*)(const void*, void*, void**, void**);
RuntimeInvoke original_invoke = nullptr;
using ThreadCurrent = void* (*)();
ThreadCurrent managed_thread_current = nullptr;
HMODULE game_assembly = nullptr;
std::atomic<bool> vm_ready{false};
std::atomic_flag connecting = ATOMIC_FLAG_INIT;
std::atomic<ULONGLONG> connect_after{0};
void* hook_address = nullptr;
std::chrono::steady_clock::time_point next_sample;
std::string sample_error;
std::atomic<endfield_map::cooldown::ExitStamp*> exit_stamp{nullptr};

// Only this main-thread sampler touches managed objects. Requests are prepared
// by the resource worker; geometry/search never runs in this callback.
void sample_mechanisms(const endfield_map::SampleState &sample) {
    using namespace endfield_map;
    static std::shared_ptr<const mechanisms::QueryPlan> owner;
    static std::vector<mechanisms::Observation> rows;
    static std::vector<mechanisms::Observation> inspection_rows;
    static mechanisms::Observation player_origin;
    static std::size_t inspection_cursor = 0;
    static std::vector<mechanisms::MapVarObservation> map_rows;
    static std::size_t map_cursor=0;
    static std::size_t cursor = 0;
    static ULONGLONG next = 0;
    auto &shared = presentation::state();
    auto scene = shared.scene.load();
    const auto now = GetTickCount64();
    if (!sample.valid) return; // transient actor replacement does not erase fresh observations
    if (!scene || scene->generation != sample.generation ||
        !scene->mechanism_queries || scene->mechanism_queries->scene != sample.scene) {
        owner.reset(); rows.clear(); cursor = 0; next = 0;
        player_origin={};
        inspection_rows.clear(); inspection_cursor = 0;
        map_rows.clear(); map_cursor=0; shared.map_var_observations.store({});
        shared.mechanisms.store({}); shared.mechanism_observations.store({});
        return;
    }
    if (owner != scene->mechanism_queries) {
        owner = scene->mechanism_queries;
        rows.assign(owner->requests.size(), {});
        inspection_rows.assign(owner->inspection_requests.size(), {}); inspection_cursor = 0;
        map_rows.assign(scene->support_queries.requests.size(),{}); map_cursor=0;
        cursor = 0; next = 0;
        auto base=mechanisms::interpret(*owner, rows, now);
        auto supports=mechanisms::with_support_states(*base,scene->support_queries,map_rows,now);
        auto observed=rows;observed.insert(observed.end(),inspection_rows.begin(),inspection_rows.end());
        if(!owner->manual_transports.empty()) {
            player_origin=reader.read_player_interaction_origin();observed.push_back(player_origin);
        }
        const auto composed=GetTickCount64();
        auto accesses=mechanisms::with_access_states(*supports,*owner,observed,composed);
        auto transports=mechanisms::with_manual_transport_states(*accesses,*owner,observed,composed);
        shared.mechanisms.store(mechanisms::with_effect_states(*transports,*owner,observed,map_rows,composed));
    }
    if (now < next || (owner->requests.empty() && map_rows.empty() && inspection_rows.empty())) return;
    next = now + 50;
    bool map_complete=false;
    if(!map_rows.empty()) {
        auto values=reader.read_map_vars(std::span(scene->support_queries.requests).subspan(map_cursor),8);
        if(values.empty()) {
            map_rows[map_cursor]={}; map_rows[map_cursor].request=scene->support_queries.requests[map_cursor];
            map_rows[map_cursor++].sampled_ms=now;
        } else for(auto &v:values) {
            if(map_cursor>=map_rows.size()) break;
            if(mechanisms::map_var_key(v.request)==mechanisms::map_var_key(scene->support_queries.requests[map_cursor]))
                map_rows[map_cursor]=std::move(v);
            else map_rows[map_cursor]={};
            ++map_cursor;
        }
        if(map_cursor==map_rows.size()) {map_cursor=0;map_complete=true;}
    }
    if(!owner->requests.empty()) {
    auto batch = reader.read_mechanisms(std::span(owner->requests).subspan(cursor), 8);
    if (batch.empty()) {
        rows[cursor] = {}; rows[cursor].id = owner->requests[cursor].id;
        rows[cursor++].sampled_ms = now;
    } else {
        for (auto &row : batch) {
            if (cursor >= rows.size()) break;
            if (row.id != owner->requests[cursor].id) {
                rows[cursor] = {}; rows[cursor].id = owner->requests[cursor].id;
                rows[cursor].sampled_ms = now;
                rows[cursor].error = "sample-id-mismatch";
            } else rows[cursor] = std::move(row);
            ++cursor;
        }
    }
    }
    const bool mechanisms_complete=cursor==rows.size();
    bool inspection_complete = false;
    if (!inspection_rows.empty()) {
        auto batch = reader.read_mechanisms(std::span(owner->inspection_requests).subspan(inspection_cursor), 4);
        if (batch.empty()) {
            inspection_rows[inspection_cursor] = {};
            inspection_rows[inspection_cursor].id = owner->inspection_requests[inspection_cursor].id;
            inspection_rows[inspection_cursor++].sampled_ms = now;
        } else for (auto &row : batch) {
            if (inspection_cursor >= inspection_rows.size()) break;
            auto &destination = inspection_rows[inspection_cursor];
            if (row.id == owner->inspection_requests[inspection_cursor].id) destination = std::move(row);
            else { destination = {}; destination.error = "sample-id-mismatch"; }
            ++inspection_cursor;
        }
        if (inspection_cursor == inspection_rows.size()) { inspection_cursor = 0; inspection_complete = true; }
    }
    if (mechanisms_complete || map_complete || inspection_complete) {
        auto previous = shared.mechanisms.load();
        const auto completed = GetTickCount64();
        auto base=mechanisms::interpret(*owner, rows, completed);
        auto supports=mechanisms::with_support_states(*base,scene->support_queries,map_rows,completed);
        auto observed=rows; observed.insert(observed.end(),inspection_rows.begin(),inspection_rows.end());
        if(!owner->manual_transports.empty()) {
            player_origin=reader.read_player_interaction_origin();observed.push_back(player_origin);
        }
        const auto composed=GetTickCount64();
        auto accesses=mechanisms::with_access_states(*supports,*owner,observed,composed);
        auto transports=mechanisms::with_manual_transport_states(*accesses,*owner,observed,composed);
        shared.mechanisms.store(mechanisms::with_effect_states(*transports,*owner,observed,map_rows,composed,previous.get()));
        shared.map_var_observations.store(std::make_shared<const std::vector<mechanisms::MapVarObservation>>(map_rows));
        if(mechanisms_complete) cursor = 0;
    }
    if (mechanisms_complete || inspection_complete) {
        auto observed = std::make_shared<std::vector<mechanisms::Observation>>(rows);
        observed->insert(observed->end(), inspection_rows.begin(), inspection_rows.end());
        if(player_origin.interaction.nav_origin_verified)observed->push_back(player_origin);
        shared.mechanism_observations.store(std::move(observed));
    }
}

// A local snapshot of the Mod's existing reads. Written from this maintenance
// thread, never the Unity sampler/render thread; no additional game calls.
void write_navigation_diagnostics() noexcept {
    static ULONGLONG next = 0;
    const auto now = GetTickCount64();
    if (now < next) return;
    next = now + 1000;
    try {
        auto& state = endfield_map::presentation::state();
        auto sample = state.read_sample();
        auto route = state.diagnostic_route.load();
        auto scene = state.scene.load();
        const auto& t = sample.target;
        using Json = endfield_map::assets::Json;
        Json data = {{"pid", GetCurrentProcessId()}, {"heartbeat_ms", now},
            {"build", __DATE__ " " __TIME__}, {"scene", sample.scene},
            {"generation", sample.generation}, {"sample_ms", sample.received_ms},
            {"valid", sample.valid}, {"main_hud", sample.main_hud},
            {"player", {sample.x, sample.y, sample.z}},
            {"tier", sample.tier}, {"tier_index", sample.tier_index},
            {"target", {{"status", int(t.status)}, {"key", t.key}, {"scene", t.scene},
                {"custom", bool(t.custom)}, {"position", {t.x, t.y, t.z}},
                {"tier", t.tier}, {"tier_index", t.tier_index}, {"error", t.error}}},
            {"route", nullptr}};
        data["planning"] = nullptr;
        data["recent_queries"] = Json::array();
        if (auto channel = state.navigation_progress.load())
            if (auto history = channel->history.load()) data["recent_queries"] = *history;
        data["mechanisms"] = nullptr;
        if (auto devices = state.mechanisms.load()) {
            Json report = {{"scene", devices->scene}, {"generation", devices->generation},
                {"revision", devices->revision}, {"sample_ms", devices->received_ms},
                {"devices", Json::array()}, {"controls", Json::array()}};
            if (scene && scene->metadata.contains("mechanism_graph")) {
                const auto &graph = scene->metadata["mechanism_graph"];
                report["graph"] = {{"schema", graph.value("schema", 0)},
                                    {"nodes", graph.value("nodes", Json::array()).size()},
                                    {"relations", graph.value("relations", Json::array()).size()}};
            }
            for (const auto &d : devices->devices) report["devices"].push_back({
                {"id", d.id}, {"availability", int(d.availability)}, {"can_activate", int(d.can_activate)},
                {"permanent", d.permanent_unlock}, {"raw_state", d.raw_state}, {"evidence", d.evidence},
                {"manual_puzzle", d.manual_puzzle}, {"manual_action", d.manual_action}, {"available_stops", d.available_stops}});
            for (const auto &c : devices->controls)
                report["controls"].push_back({{"id", c.id},
                                              {"target", c.target},
                                              {"position", {c.position.x, c.position.y, c.position.z}},
                                              {"can_activate", int(c.can_activate)},
                                              {"permanent", c.permanent_unlock},
                                              {"manual_puzzle", c.manual_puzzle}, {"interaction_regions", c.regions},
                                              {"evidence", c.evidence}});
            if (auto observations = state.mechanism_observations.load()) {
                report["observations"] = Json::array();
                for (const auto &o : *observations) {
                    auto row=endfield_map::mechanisms::observation_json(o);
                    // Retain diagnostic aliases consumed by existing captures.
                    row["sample_ms"]=o.sampled_ms; row["template"]=o.actual_template;
                    row["component"]=o.component_type;
                    row["locked_gameplay"]=o.root_locked_gameplay?Json(*o.root_locked_gameplay):Json();
                    row["locked_progress"]=o.root_locked_progress?Json(*o.root_locked_progress):Json();
                    report["observations"].push_back(std::move(row));
                }
            }
            data["mechanisms"] = std::move(report);
        }
        if(auto observations=state.map_var_observations.load()) {
            data["support_map_vars"]=Json::array();
            for(const auto &o:*observations) {
                auto row=Json(o);
                row["map_id"]=o.request.map_id;row["int_key"]=o.request.int_key?Json(*o.request.int_key):Json();
                row["string_key"]=o.request.string_key;row["sample_ms"]=o.sampled_ms;
                data["support_map_vars"].push_back(std::move(row));
            }
        }
        if(scene && scene->metadata.contains("support_diagnostics"))
            data["support_extraction"]=scene->metadata["support_diagnostics"];
        if(scene && scene->metadata.contains("effect_diagnostics"))
            data["effect_extraction"]=scene->metadata["effect_diagnostics"];
        if(auto channel=state.navigation_progress.load())
            if(auto p=channel->latest.load(); p && p->generation==sample.generation && endfield_map::same_target(p->target,t))
                data["planning"]=endfield_map::navigation::progress_json(*p);
        data["static_collision"] = nullptr;
        if (scene && scene->surfaces && scene->surfaces->obstacles) {
            const auto& o = *scene->surfaces->obstacles;
            data["static_collision"] = {{"center", {o.center.x,o.center.y,o.center.z}},
                {"radius", o.radius}, {"half_height", o.half_height}, {"complete", false}};
        }
        if (route && endfield_map::same_target(route->target, t)) {
            auto& r = *route;
            data["route"] = {{"status", int(r.status)}, {"error", r.error},
                {"endpoint", endfield_map::navigation::endpoint_name(r.endpoint)},
                {"target_visible", r.target_visible}, {"target_search_limited", r.target_search_limited},
                {"final_transition_started", r.final_transition_started},
                {"target_contact", {r.target_contact.x,r.target_contact.y,r.target_contact.z}},
                {"updating", r.updating},
                {"support_pending", r.support_pending},
                {"mechanisms_pending", r.mechanisms_pending},
                {"origin", {r.origin.x, r.origin.y, r.origin.z}},
                {"destination", {r.destination.x, r.destination.y, r.destination.z}},
                {"selected", r.selected}, {"floor_selection", r.floor_selection},
                {"start_face", r.start_face}, {"goal_face", r.goal_face},
                {"approach_face", r.approach_face}, {"approach", {r.approach.x,r.approach.y,r.approach.z}},
                {"distance", r.distance}, {"segments", r.segments.size()},
                {"needs_check", r.needs_check}, {"candidates", Json::array()}};
            for (auto c : r.candidates)
                data["route"]["candidates"].push_back({{"position", {c.point.x, c.point.y, c.point.z}},
                    {"face", c.face}, {"tier", c.tier}, {"tier_index", c.tier_index}});
            data["route"]["first_action"] = nullptr;
            data["route"]["door_dependencies"] = Json::array();
            for (std::size_t i = 0; i < r.segments.size(); ++i)
                if (!r.segments[i].gates.empty())
                    data["route"]["door_dependencies"].push_back(
                        {{"segment", i}, {"doors", r.segments[i].gates}});
            float approach_distance = 0;
            for (const auto& e : r.segments) {
                if (e.action != endfield_map::navigation::Action::walk) {
                    data["route"]["first_action"] = {
                        {"action", endfield_map::navigation::action_name(e.action)},
                        {"a", {e.a.x,e.a.y,e.a.z}}, {"b", {e.b.x,e.b.y,e.b.z}},
                        {"approach_distance", approach_distance},
                        {"device", e.device}, {"sprint", e.sprint}, {"needs_check", e.needs_check}, {"manual_puzzle", e.manual_puzzle}};
                    break;
                }
                const auto dx = e.b.x-e.a.x, dy = e.b.y-e.a.y, dz = e.b.z-e.a.z;
                approach_distance += std::sqrt(dx*dx+dy*dy+dz*dz);
            }
        }
        auto directory = endfield_map::presentation::settings_path().parent_path();
        std::filesystem::create_directories(directory);
        auto path = directory / (L"navigation-" + std::to_wstring(GetCurrentProcessId()) + L".json");
        auto temporary = path;
        temporary += L".tmp";
        { std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
          file << data.dump(2); file.flush(); if (!file) return; }
        MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
    } catch (...) {
        // Diagnostics must never interrupt the overlay or retry the game reader.
    }
}

void status(RuntimeState state, const std::string& message) {
    InterlockedIncrement(&control->sequence);
    control->state = static_cast<LONG>(state);
    control->samples = sample_count.load();
    control->heartbeat_ms = GetTickCount64();
    const size_t length = (std::min)(message.size(), sizeof(control->message) - 1);
    std::memset(control->message, 0, sizeof(control->message));
    std::memcpy(control->message, message.data(), length);
    InterlockedIncrement(&control->sequence);
}

bool create_control() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    DWORD size = 0;
    const BOOL read = GetTokenInformation(token, TokenUser, user, sizeof(user), &size);
    CloseHandle(token);
    if (!read) return false;
    wchar_t* sid = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user)->User.Sid, &sid)) return false;
    const std::wstring sddl = L"D:(A;;GA;;;SY)(A;;GA;;;" + std::wstring(sid) + L")S:(ML;;NW;;;ME)";
    LocalFree(sid);
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                              &descriptor, nullptr)) return false;
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
    control_mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE, 0,
                                         sizeof(Control), endfield_map::control_name(GetCurrentProcessId()).c_str());
    const DWORD error = GetLastError();
    LocalFree(descriptor);
    if (!control_mapping) return false;
    if (error == ERROR_ALREADY_EXISTS) {
        CloseHandle(control_mapping);
        control_mapping = nullptr;
        return false;
    }
    control = static_cast<Control*>(MapViewOfFile(control_mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Control)));
    if (!control) { CloseHandle(control_mapping); control_mapping = nullptr; return false; }
    control->size = sizeof(Control);
    control->version = endfield_map::control_version;
    control->pid = GetCurrentProcessId();
    control->desired_enabled = 1;
    status(RuntimeState::Starting, "Waiting for the game's IL2CPP runtime");
    MemoryBarrier();
    control->magic = endfield_map::control_magic;
    return true;
}

void on_execute_tasks(const void* method) {
    original_execute(method);
    if (!sampling.load(std::memory_order_acquire)) return;
    // Recursive updates, HUD maintenance and toggles must never stall the game.
    std::unique_lock lock(sampler_lock, std::try_to_lock);
    if (!lock.owns_lock() || !sampling.load(std::memory_order_relaxed)) return;
    const auto now = std::chrono::steady_clock::now();
    if (now < next_sample) {
        if (track_camera) {
            auto axes = reader.camera_axes();
            auto &state = endfield_map::presentation::state();
            std::lock_guard guard(state.sample_lock);
            state.sample.camera = axes;
            state.sample.camera_ms = GetTickCount64();
        }
        return;
    }
    next_sample = now + std::chrono::microseconds(33334);
    try {
        auto sample = reader.sample_state();
        sample_mechanisms(sample);
        track_camera = sample.valid && sample.main_hud != 0;
        endfield_map::presentation::publish(sample);
        sample_count.fetch_add(1, std::memory_order_relaxed);
        sample_error = reader.last_error();
    } catch (const std::exception& error) {
        sample_error = error.what();
    } catch (...) {
        sample_error = "Unexpected sampler failure";
    }
}

void* on_runtime_invoke(const void* method, void* object, void** arguments, void** exception) {
    void* result = original_invoke(method, object, arguments, exception);
    // Reuse the game's already attached thread. A non-null domain on a newly
    // created native thread does not prove that GC registration is ready.
    if (vm_ready.load(std::memory_order_acquire) || GetTickCount64() < connect_after.load() ||
        !managed_thread_current() || connecting.test_and_set(std::memory_order_acquire)) return result;
    try {
        if (!vm_ready.load(std::memory_order_acquire)) {
            if (reader.connect(game_assembly)) vm_ready.store(true, std::memory_order_release);
            else connect_after.store(GetTickCount64() + 250);
        }
    } catch (...) { connect_after.store(GetTickCount64() + 1000); }
    connecting.clear(std::memory_order_release);
    return result;
}

bool wait_for_vm() {
    const ULONGLONG deadline = GetTickCount64() + 180000;
    while (!(game_assembly = GetModuleHandleW(L"GameAssembly.dll"))) {
        if (GetTickCount64() >= deadline) {
            status(RuntimeState::Failed, "GameAssembly.dll did not load");
            return false;
        }
        Sleep(100);
    }
    const auto invoke = GetProcAddress(game_assembly, "il2cpp_runtime_invoke");
    managed_thread_current = reinterpret_cast<ThreadCurrent>(GetProcAddress(game_assembly, "il2cpp_thread_current"));
    if (!invoke || !managed_thread_current) {
        status(RuntimeState::Failed, "Game runtime is missing its invocation or thread exports");
        return false;
    }
    auto result = MH_Initialize();
    if (result == MH_ERROR_ALREADY_INITIALIZED) result = MH_OK;
    if (result == MH_OK) result = MH_CreateHook(reinterpret_cast<void*>(invoke),
        reinterpret_cast<void*>(&on_runtime_invoke), reinterpret_cast<void**>(&original_invoke));
    if (result == MH_OK) result = MH_EnableHook(reinterpret_cast<void*>(invoke));
    if (result != MH_OK) {
        status(RuntimeState::Failed, std::string("Cannot observe runtime initialization: ") + MH_StatusToString(result));
        return false;
    }
    while (!vm_ready.load(std::memory_order_acquire)) {
        if (GetTickCount64() >= deadline) {
            status(RuntimeState::Failed, "Game managed runtime initialization timed out");
            return false;
        }
        const auto error = reader.last_error();
        status(RuntimeState::Starting, error.empty() ? "Waiting for the game to initialize managed execution" : error);
        Sleep(100);
    }
    return true;
}

bool install_callback() {
    hook_address = reader.frame_callback();
    if (!hook_address) return false;
    auto result = MH_CreateHook(hook_address, reinterpret_cast<void*>(&on_execute_tasks),
                           reinterpret_cast<void**>(&original_execute));
    if (result == MH_OK) result = MH_EnableHook(hook_address);
    if (result != MH_OK) {
        status(RuntimeState::Failed, std::string("Cannot register frame callback: ") + MH_StatusToString(result));
        return false;
    }
    return true;
}

DWORD WINAPI run(void* module) {
    // Hook callbacks can be entered until process exit. Pin their code and keep
    // disabling confined to our sampler and presentation lifetime.
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<const wchar_t*>(module), &pinned)) return 1;
    if (!create_control()) return 2;
    try {
        try {exit_stamp.store(new endfield_map::cooldown::ExitStamp(endfield_map::cooldown::path()),std::memory_order_release);}catch(const std::exception&){/* Preferences may be unwritable; sampling still works. */}
        if (!endfield_map::presentation::install_graphics()) {
            status(RuntimeState::Failed, "Native graphics bootstrap failed: " + endfield_map::presentation::state().last_error());
            return 6;
        }
        // The independent launcher resumes the primary game thread only after
        // both graphics API observers are installed, before Unity creates devices.
        const auto bootstrap_name=L"Local\\EndfieldMap.GraphicsBootstrap."+std::to_wstring(GetCurrentProcessId());
        HANDLE ready=CreateEventW(nullptr,TRUE,TRUE,bootstrap_name.c_str());
        if (!ready) {status(RuntimeState::Failed,"Cannot publish graphics bootstrap readiness");return 7;}
        if (!wait_for_vm()) return 3;
        CloseHandle(ready);
        if (!install_callback()) return 4;
        bool active = false;
        ULONGLONG retry_at = 0;
        for (;;) {
            const bool desired = InterlockedCompareExchange(&control->desired_enabled, 0, 0) != 0;
            if (desired && !active && GetTickCount64() >= retry_at) {
                if (endfield_map::presentation::start()) {
                    { std::lock_guard lock(sampler_lock); next_sample = {}; sample_error.clear(); }
                    active = true;
                    sampling.store(true, std::memory_order_release);
                } else {
                    retry_at = GetTickCount64() + 10000;
                    status(RuntimeState::Failed, "Cannot start native map, Windows error " + std::to_string(GetLastError()));
                }
            }
            if (!desired) {
                sampling.store(false, std::memory_order_release);
                if (active) {
                    // Wait only on our worker, while a last in-flight read finishes.
                    std::lock_guard lock(sampler_lock);
                    endfield_map::presentation::stop();
                    active = false;
                }
                retry_at = 0;
                status(RuntimeState::Disabled, "Map disabled");
            } else if (active) {
                // The callback skips this lock while restarting a failed HUD.
                std::lock_guard lock(sampler_lock);
                const bool healthy = endfield_map::presentation::maintain();
                const auto presentation_error=endfield_map::presentation::state().last_error();
                const auto& graphics=endfield_map::presentation::state();
                std::string native_status="Reading game position; ";
                native_status+=graphics.backend==1?"DX11":graphics.backend==2?"Vulkan":"awaiting graphics";
                native_status+="; drawn="+std::to_string(graphics.drawn_frames.load())+"; worker="+std::to_string(graphics.worker_pid.load());
                native_status+="; seen="+std::to_string(graphics.seen_frames.load())+"; busy="+std::to_string(graphics.busy_frames.load())+"; contention="+std::to_string(graphics.contended_frames.load())+"; hidden="+std::to_string(graphics.hidden_frames.load());
                if(auto scene=graphics.scene.load()) {
                    native_status+="; scene="+scene->metadata.value("scene_id",std::string())+"; markers="+std::to_string(scene->markers.size())+"; visible=";
                    for(unsigned i=0;i<3;++i){if(i)native_status+="/";native_status+=std::to_string(graphics.marker_glyphs[i].load());}
                }
                if(!presentation_error.empty())native_status=presentation_error;
                status(healthy ? RuntimeState::Running : RuntimeState::Failed,
                       healthy ? (sample_error.empty() ? native_status : sample_error) : "Recovering native map");
            }
            write_navigation_diagnostics();
            Sleep(100);
        }
    } catch (const std::exception& error) {
        sampling.store(false, std::memory_order_release);
        { std::lock_guard lock(sampler_lock);
          endfield_map::presentation::stop();
        }
        status(RuntimeState::Failed, error.what());
    } catch (...) {
        sampling.store(false, std::memory_order_release);
        { std::lock_guard lock(sampler_lock);
          endfield_map::presentation::stop();
        }
        status(RuntimeState::Failed, "Unexpected runtime failure");
    }
    return 5;
}
} // namespace

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void*) {
    if(reason==DLL_PROCESS_DETACH)if(auto stamp=exit_stamp.load(std::memory_order_acquire))stamp->mark();
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        HANDLE thread = CreateThread(nullptr, 0, run, module, 0, nullptr);
        if (!thread) return FALSE;
        CloseHandle(thread);
    }
    return TRUE;
}
