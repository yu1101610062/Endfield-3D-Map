#include "state.hpp"
#include "assets/packet.hpp"
#include "navigation/effects.hpp"
#include "worker_protocol.hpp"
#include "win32_raii.hpp"
#include <bcrypt.h>
#include <thread>
#include <chrono>

namespace endfield_map::presentation {
namespace {
using namespace assets;
using win32::Handle;
struct Worker {
    Handle job, mapping, command, response, parent, process;
    win32::Mapping view;
    ipc::Shared *shared = nullptr;
    std::uint64_t serial = 0;
    Worker() {
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        job = Handle(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
        limit.BasicLimitInformation.LimitFlags =
            JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        limit.ProcessMemoryLimit = 2ull * 1024 * 1024 * 1024;
        win32::check(
            job.h && SetInformationJobObject(job.h, JobObjectExtendedLimitInformation, &limit, sizeof(limit)),
            "Create asset worker lifetime");
        mapping = Handle(
            CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(ipc::Shared), nullptr));
        command = Handle(CreateEventW(&sa, FALSE, FALSE, nullptr));
        response = Handle(CreateEventW(&sa, FALSE, FALSE, nullptr));
        win32::check(mapping.h && command.h && response.h, "Create worker channel");
        view.p = MapViewOfFile(mapping.h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(ipc::Shared));
        win32::check(view.p != nullptr, "Map worker channel");
        shared = static_cast<ipc::Shared *>(view.p);
        // Only the header and used payload pages are committed/touched.
        shared->signature = ipc::magic;
        shared->protocol = ipc::version;
        shared->size = sizeof(ipc::Shared);
        shared->owner_pid = GetCurrentProcessId();
        win32::check(BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&shared->session),
                                     sizeof(shared->session), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0 &&
                         shared->session,
                     "Create worker session");
        parent =
            Handle(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, TRUE, GetCurrentProcessId()));
        win32::check(parent.h != nullptr, "Create parent lifetime handle");
        HANDLE inherited[]{mapping.h, command.h, response.h, parent.h};
        win32::Attributes attributes(2);
        attributes.set(PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited));
        attributes.set(PROC_THREAD_ATTRIBUTE_JOB_LIST, &job.h, sizeof(job.h));
        auto exe = win32::self_path().parent_path() / L"EndfieldMap.exe";
        // Hold a read-only, non-replaceable handle through CreateProcess to close
        // the executable replacement race. No path is accepted from a game asset.
        Handle executable(CreateFileW(exe.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        win32::check(executable.h && GetFileInformationByHandle(executable.h, &info) &&
                         !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT),
                     "Open packaged assets worker");
        std::wstring args = L"\"" + exe.wstring() + L"\" --worker";
        for (auto h : inherited)
            args += L" " + std::to_wstring(reinterpret_cast<std::uintptr_t>(h));
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
        startup.StartupInfo.wShowWindow = SW_HIDE;
        startup.lpAttributeList = attributes.data;
        PROCESS_INFORMATION child{};
        win32::check(
            CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, TRUE,
                           EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                           nullptr, exe.parent_path().c_str(), &startup.StartupInfo, &child),
            "Start native assets worker");
        process = Handle(child.hProcess);
        Handle thread(child.hThread);
        state().worker_pid = child.dwProcessId;
        for (auto h : inherited)
            SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);
    }
    ~Worker() {
        if (shared) {
            InterlockedExchange(&shared->stop, 1);
            SetEvent(command.h);
        }
        if (process.h)
            WaitForSingleObject(process.h, 1000);
        job.reset();
        if (process.h)
            WaitForSingleObject(process.h, 1000);
        state().worker_pid = 0;
    }
    std::uint64_t request(ipc::Kind kind, const SampleState &sample, int tier,
                          const std::shared_ptr<const RoiFrame> &roi = {}) {
        ipc::Request r;
        r.serial = ++serial;
        r.generation = sample.generation;
        r.kind = kind;
        r.tier = tier;
        r.sample = sample;
        std::memcpy(r.scene, sample.scene, sizeof(r.scene));
        if (roi) {
            require(roi->image.rgba.size() <= ipc::roi_capacity, "Minimap ROI budget exceeded");
            r.captured_ms = roi->captured_ms;
            r.width = roi->image.width;
            r.height = roi->image.height;
            r.bytes = unsigned(roi->image.rgba.size());
        }
        InterlockedIncrement(&shared->request_sequence);
        MemoryBarrier();
        shared->request = r;
        if (roi)
            std::copy(roi->image.rgba.begin(), roi->image.rgba.end(), shared->roi.begin());
        MemoryBarrier();
        InterlockedIncrement(&shared->request_sequence);
        SetEvent(command.h);
        return serial;
    }
    bool receive(ipc::Response &reply, Bytes &data) {
        if (!InterlockedCompareExchange(&shared->response_pending, 0, 0))
            return false;
        MemoryBarrier();
        reply = shared->response;
        bool valid = reply.session == shared->session && reply.bytes <= ipc::bulk_capacity;
        if (valid)
            data.assign(shared->bulk.begin(), shared->bulk.begin() + reply.bytes);
        InterlockedExchange(&shared->response_pending, 0);
        SetEvent(command.h);
        require(valid && (!reply.success || crc32(data) == reply.crc), "Invalid assets response");
        return true;
    }
};
std::mutex lifecycle;
std::thread service;
std::atomic<bool> quit = false;
template <class T> std::vector<T> unpack_vector(const Json &data) {
    require(data.is_binary(), "Invalid mesh payload");
    auto &b = data.get_binary();
    require(b.size() % sizeof(T) == 0 && b.size() <= allocation_limit, "Invalid mesh byte count");
    std::vector<T> out(b.size() / sizeof(T));
    std::memcpy(out.data(), b.data(), b.size());
    return out;
}
void run() {
    auto &s = state();
    std::uint64_t revision = 0;
    while (!quit.load())
        try {
            Worker worker;
            std::uint64_t generation = ~0ull, pending = 0, last_roi = 0;
            ipc::Kind pending_kind = ipc::Kind::none;
            std::string scene_id;
            bool scene_done = false;
            int plan_tier = INT_MIN;
            ULONGLONG retry_at = 0, settings_saved = 0;
            while (!quit.load()) {
                if (GetTickCount64() - settings_saved >= 1000)
                    if (auto config = s.settings.exchange({})) {
                        settings_saved = GetTickCount64();
                        try {
                            auto path = settings_path();
                            std::filesystem::create_directories(path.parent_path());
                            auto temp = path;
                            temp += L".tmp";
                            write_file(temp,
                                       assets::View(reinterpret_cast<const std::uint8_t *>(config->data()),
                                                    config->size()));
                            win32::check(MoveFileExW(temp.c_str(), path.c_str(),
                                                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH),
                                         "Save map preferences");
                        } catch (const std::exception &e) {
                            s.fail(e.what());
                        }
                    }
                if (WaitForSingleObject(worker.process.h, 0) != WAIT_TIMEOUT)
                    throw std::runtime_error("Native asset worker exited");
                auto sample = s.read_sample();
                if (sample.valid && sample.scene[0]) {
                    if (sample.generation != generation || scene_id != sample.scene) {
                        generation = sample.generation;
                        scene_id = sample.scene;
                        scene_done = false;
                        plan_tier = INT_MIN;
                        s.scene.store({});
                        s.plan.store({});
                        s.fail({});
                        s.visual_tier = -1;
                        s.visual_captured = 0;
                        s.roi.store({});
                        last_roi = 0;
                        pending = worker.request(ipc::Kind::scene, sample, -1);
                        pending_kind = ipc::Kind::scene;
                        retry_at = 0;
                    }
                    auto loaded = s.scene.load();
                    int tier = sample.tier > 0 ? sample.tier : -1;
                    if (sample.tier < 0 && GetTickCount64() - s.visual_captured.load() <= 700 &&
                        s.visual_tier.load() > 0)
                        tier = s.visual_tier.load();
                    s.needs_roi = sample.tier < 0 && loaded && loaded->metadata.value("has_plan", false) &&
                                  !loaded->metadata.at("tier_names").empty() && sample.main_hud != 0;
                    if (loaded && tier > 0 &&
                        !loaded->metadata.at("tier_names").contains(std::to_string(tier)))
                        tier = -1;
                    if (!scene_done && !pending && GetTickCount64() >= retry_at) {
                        pending = worker.request(ipc::Kind::scene, sample, -1);
                        pending_kind = ipc::Kind::scene;
                    }
                    if (scene_done &&
                        (!pending || (pending_kind == ipc::Kind::visual_tier && sample.tier >= 0)) &&
                        loaded && loaded->metadata.value("has_plan", false) && tier != plan_tier &&
                        GetTickCount64() >= retry_at) {
                        s.plan.store({});
                        pending = worker.request(ipc::Kind::plan, sample, tier);
                        pending_kind = ipc::Kind::plan;
                        plan_tier = tier;
                    }
                    if (!pending && s.needs_roi && GetTickCount64() >= retry_at) {
                        auto roi = s.roi.load();
                        if (roi && roi->sample.generation == generation && roi->captured_ms > last_roi &&
                            GetTickCount64() - roi->captured_ms <= 700) {
                            last_roi = roi->captured_ms;
                            pending = worker.request(ipc::Kind::visual_tier, roi->sample, -1, roi);
                            pending_kind = ipc::Kind::visual_tier;
                        }
                    }
                } else {
                    s.needs_roi = false;
                    s.visual_tier = -1;
                    s.visual_captured = 0;
                }
                ipc::Response response;
                Bytes payload;
                if (worker.receive(response, payload) && response.serial == pending &&
                    response.generation == generation) {
                    pending = 0;
                    if (!response.success) {
                        s.fail(response.error);
                        retry_at = GetTickCount64() + 10000;
                        if (response.kind == ipc::Kind::plan)
                            plan_tier = INT_MIN;
                    } else {
                        auto data = decode_packet_json(payload);
                        s.fail({});
                        if (response.kind == ipc::Kind::scene) {
                            require(data.value("scene_id", std::string()) == scene_id,
                                    "Scene identity mismatch");
                            auto next = std::make_shared<SceneData>();
                            next->generation = generation;
                            next->revision = ++revision;
                            auto &mesh = data.at("mesh");
                            next->mesh.triangles = unpack_vector<Vertex>(mesh.at("triangles"));
                            next->mesh.lines = unpack_vector<Vertex>(mesh.at("lines"));
                            next->mesh.sides = unpack_vector<Vertex>(mesh.at("sides"));
                            require(next->mesh.triangles.size() % 3 == 0 &&
                                        next->mesh.sides.size() % 3 == 0 && next->mesh.lines.size() % 2 == 0,
                                    "Invalid mesh topology");
                            for (auto *verts : {&next->mesh.triangles, &next->mesh.lines, &next->mesh.sides})
                                for (auto &v : *verts)
                                    require(std::isfinite(v.position.x) && std::isfinite(v.position.y) &&
                                                std::isfinite(v.position.z),
                                            "Invalid mesh coordinate");
                            auto b = mesh.at("bounds").get<std::array<float, 6>>();
                            next->mesh.low = {b[0], b[1], b[2]};
                            next->mesh.high = {b[3], b[4], b[5]};
                            if (data.contains("connections"))
                                data.at("connections").get_to(next->connections);
                            for (auto &mark : data.at("mechanisms")) {
                                auto p = mark.at("position").get<std::array<float, 3>>();
                                Marker m;
                                m.position = {p[0], p[1], p[2]};
                                m.kind = mark.at("kind");
                                m.label = mark.at("label");
                                if (!mark.at("tier_index").is_null())
                                    m.tier_index = mark.at("tier_index");
                                next->markers.push_back(std::move(m));
                            }
                            data.erase("mesh");
                            next->surfaces = traversal::load_scene(
                                win32::self_path().parent_path(), data);
                            if(data.contains("navigation")) {
                                auto nav=std::make_shared<navigation::Scene>();
                                nav->id=scene_id;nav->generation=generation;nav->revision=next->revision;
                                const auto &packet=data.at("navigation");
                                nav->faces=unpack_vector<NavigationFace>(packet.at("faces"));
                                nav->triangles=unpack_vector<Point>(packet.at("triangles"));
                                nav->owners=unpack_vector<unsigned>(packet.at("owners"));
                                nav->connections=next->connections;nav->surfaces=next->surfaces;
                                auto effects=navigation::effect_connections(data.value("effects",std::vector<assets::EffectGeometry>{}));
                                nav->connections.insert(nav->connections.end(),effects.begin(),effects.end());
                                nav->supports=data.value("supports",std::vector<assets::SupportPatch>{});
                                nav->floors=data.value("floor_regions",Json::array());
                                next->navigation=std::move(nav);data.erase("navigation");
                            }
                            next->mechanism_queries = mechanisms::query_plan(data, generation);
                            next->support_queries = mechanisms::support_query_plan(data);
                            next->metadata = std::move(data);
                            s.scene.store(next);
                            scene_done = true;
                        } else if (response.kind == ipc::Kind::plan) {
                            auto next = std::make_shared<PlanData>();
                            next->generation = generation;
                            next->revision = ++revision;
                            next->tier = response.tier;
                            next->image.width = data.at("width");
                            next->image.height = data.at("height");
                            require(next->image.width && next->image.height && next->image.width <= 16384 &&
                                        next->image.height <= 16384,
                                    "Invalid plan dimensions");
                            auto &bytes = data.at("rgba").get_binary();
                            require(bytes.size() == std::uint64_t(next->image.width) * next->image.height * 4,
                                    "Invalid plan pixel count");
                            next->image.rgba = std::move(bytes);
                            s.plan.store(next);
                        } else if (response.kind == ipc::Kind::visual_tier) {
                            auto captured = data.value("captured_ms", std::uint64_t(0));
                            if (data.value("valid", false) && GetTickCount64() - captured <= 700 &&
                                s.read_sample().tier < 0) {
                                s.visual_tier = data.at("tier").get<int>();
                                s.visual_captured = captured;
                            } else {
                                s.visual_tier = -1;
                                s.visual_captured = 0;
                            }
                        }
                    }
                }
                WaitForSingleObject(worker.response.h, 40);
            }
        } catch (const std::exception &e) {
            s.fail(e.what());
            s.scene.store({});
            s.plan.store({});
            for (int i = 0; i < 50 && !quit.load(); ++i)
                Sleep(100);
        }
}
} // namespace
SharedState &state() {
    static auto *s = new SharedState;
    return *s;
}
std::filesystem::path settings_path() {
    wchar_t path[32768]{};
    auto n = GetEnvironmentVariableW(L"LOCALAPPDATA", path, 32768);
    require(n && n < 32768, "Cannot locate user preferences");
    return std::filesystem::path(path) / L"Endfield3DMap" / L"native-settings.json";
}
bool start() {
    std::lock_guard lock(lifecycle);
    if (service.joinable())
        return true;
    quit = false;
    state().enabled = true;
    try {
        service = std::thread(run);
        return true;
    } catch (...) {
        state().enabled = false;
        return false;
    }
}
void stop() {
    std::lock_guard lock(lifecycle);
    state().enabled = false;
    state().needs_roi = false;
    quit = true;
    if (service.joinable())
        service.join();
    state().scene.store({});
    state().plan.store({});
    state().roi.store({});
    state().visual_tier = -1;
    state().publish({});
}
bool maintain() {
    return state().enabled.load();
}
void publish(const SampleState &sample) {
    if (valid_sample(sample))
        state().publish(sample);
}
void publish_roi(std::shared_ptr<const RoiFrame> roi) {
    if (state().needs_roi && roi->sample.tier < 0)
        state().roi.store(std::move(roi));
}
} // namespace endfield_map::presentation
