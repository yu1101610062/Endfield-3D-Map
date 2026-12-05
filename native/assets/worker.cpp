#include "worker.hpp"
#include "packet.hpp"
#include "scene.hpp"
#include "worker_protocol.hpp"
#include "win32_raii.hpp"
#include "collision.hpp"
#include <memory>
#include <deque>
#include <limits>
#ifdef MAP_NATIVE_VISION
#include "vision.hpp"
#include <opencv2/core.hpp>
#endif

namespace endfield_map::assets {
namespace {
void prepare_collision(Installation &installed, Scene &scene, const Cancel &cancel) {
    // Runs in the asset worker process, never in a gameplay callback. The
    // runtime builds its immutable BVH on its own background loader afterwards.
    const auto directory = win32::self_path().parent_path();
    const auto path = directory / L"traversal" / std::to_string(scene.version) / (scene.id + ".bin");
    try {
        auto sidecar = path;
        sidecar += L".json";
        if (collision_cache_matches(path, scene.id, scene.version)) {
            try {
                auto saved = Json::parse(read_file(sidecar, 1024 * 1024));
                if (saved.value("generator_revision", 0u) == collision_generator_revision &&
                    saved.value("scene", "") == scene.id && saved.value("version", 0u) == scene.version)
                    return;
            } catch (const std::exception &) {
            }
        }
        if (!std::filesystem::exists(path) &&
            collision_cache_matches(directory / L"traversal.bin", scene.id, scene.version))
            return;
        auto report = installed.collision_cache(scene.id, path, cancel).dump(2);
        write_file(sidecar, View(reinterpret_cast<const std::uint8_t *>(report.data()), report.size()));
    } catch (const std::exception &e) {
        cancellation(cancel);
        scene.warnings.push_back(std::string("Static collision cache unavailable: ") + e.what());
    }
}
} // namespace
int worker_main(std::span<const std::wstring> arguments) noexcept {
    // Keep this entry point silent: it also runs inside the GUI launcher binary.
    if (arguments.size() != 5 || arguments.front() != L"--worker")
        return 2;
    try {
        std::uintptr_t handles[4]{};
        for (size_t i = 0; i < 4; ++i) {
            const auto &text = arguments[i + 1];
            if (text.empty() || text.find_first_not_of(L"0123456789") != std::wstring::npos)
                return 2;
            size_t consumed = 0;
            const auto value = std::stoull(text, &consumed);
            if (consumed != text.size() || !value || value >= std::numeric_limits<std::uintptr_t>::max())
                return 2;
            handles[i] = static_cast<std::uintptr_t>(value);
        }
        return run_worker(handles[0], handles[1], handles[2], handles[3]);
    } catch (const std::invalid_argument &) {
        return 2;
    } catch (const std::out_of_range &) {
        return 2;
    } catch (...) {
        return 1;
    }
}
int run_worker(std::uintptr_t map_value, std::uintptr_t command_value, std::uintptr_t response_value,
               std::uintptr_t parent_value) {
    HANDLE mapping = reinterpret_cast<HANDLE>(map_value), command = reinterpret_cast<HANDLE>(command_value),
           response = reinterpret_cast<HANDLE>(response_value),
           parent = reinterpret_cast<HANDLE>(parent_value);
    auto *shared =
        static_cast<ipc::Shared *>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(ipc::Shared)));
    if (!shared)
        return 2;
    struct Cleanup {
        ipc::Shared *shared;
        HANDLE handles[4];
        ~Cleanup() {
            UnmapViewOfFile(shared);
            for (auto h : handles)
                CloseHandle(h);
        }
    } cleanup{shared, {mapping, command, response, parent}};
    if (!ipc::valid(*shared))
        return 3;
    DWORD pid = GetProcessId(parent);
    if (pid != shared->owner_pid || WaitForSingleObject(parent, 0) != WAIT_TIMEOUT)
        return 4;
    wchar_t game[32768]{};
    DWORD length = 32768;
    if (!QueryFullProcessImageNameW(parent, 0, game, &length))
        return 5;
    // The game path is derived from the owned parent handle, never from asset data.
    std::filesystem::path root = std::filesystem::path(game).parent_path();
    std::unique_ptr<Installation> installed;
    std::unique_ptr<Scene> scene;
    navchunks::Selection selection;
    struct CachedPlan {
        std::string scene;
        int tier;
        Image image;
    };
    std::deque<CachedPlan> plans;
    size_t cached_bytes = 0;
#ifdef MAP_NATIVE_VISION
    cv::setNumThreads(1);
    VisualTier vision;
#endif
    auto stopping = [&] {
        return InterlockedCompareExchange(&shared->stop, 0, 0) != 0 ||
               WaitForSingleObject(parent, 0) != WAIT_TIMEOUT;
    };
    std::uint64_t handled = 0;
    HANDLE waits[]{parent, command};
    for (;;) {
        if (stopping())
            return 0;
        ipc::Request request;
        Bytes pixels;
        if (!ipc::snapshot_request(*shared, request, &pixels) || !request.serial ||
            request.serial == handled) {
            WaitForMultipleObjects(2, waits, FALSE, 250);
            continue;
        }
        handled = request.serial;
        auto cancelled = [&] {
            ipc::Request newest;
            return stopping() || (ipc::snapshot_request(*shared, newest) && newest.serial != request.serial);
        };
        ipc::Response reply;
        reply.serial = request.serial;
        reply.generation = request.generation;
        reply.session = shared->session;
        reply.kind = request.kind;
        reply.tier = request.tier;
        Bytes payload;
        try {
            if (!installed)
                installed = std::make_unique<Installation>(root, cancelled);
            if (request.kind == ipc::Kind::scene || request.kind == ipc::Kind::scene_preview) {
                const auto next = pixels.empty() ? navchunks::Selection{} : Json::from_cbor(pixels).get<navchunks::Selection>();
                require(next.size() <= 8192, "Navigation selection budget exceeded");
                if (next != selection) { scene.reset(); selection = next; }
            }
            if (!scene || scene->id != request.scene)
                scene = std::make_unique<Scene>(installed->load_base(request.scene, cancelled, false, selection));
            Json packet;
            if (request.kind == ipc::Kind::scene) {
                installed->complete_scene(*scene, cancelled);
                const auto before_collision = GetTickCount64();
                prepare_collision(*installed, *scene, cancelled);
                scene->load_timings_ms["collision_cache"] = GetTickCount64()-before_collision;
                payload = encode_scene_packet(*scene, cancelled);
            } else if (request.kind == ipc::Kind::scene_preview) {
                payload = encode_scene_packet(*scene, cancelled);
            } else if (request.kind == ipc::Kind::plan) {
                auto hit = std::find_if(plans.begin(), plans.end(), [&](const auto &p) {
                    return p.scene == scene->id && p.tier == request.tier;
                });
                if (hit == plans.end()) {
                    auto img = installed->plan(*scene, request.tier, cancelled);
                    while (!plans.empty() && cached_bytes + img.rgba.size() > 96u * 1024 * 1024) {
                        cached_bytes -= plans.front().image.rgba.size();
                        plans.pop_front();
                    }
                    cached_bytes += img.rgba.size();
                    plans.push_back({scene->id, request.tier, std::move(img)});
                    hit = std::prev(plans.end());
                }
                const auto &img = hit->image;
                packet = {{"width", img.width}, {"height", img.height}, {"rgba", Json::binary(img.rgba)}};
            }
#ifdef MAP_NATIVE_VISION
            else if (request.kind == ipc::Kind::visual_tier)
                packet = vision.observe(*installed, *scene, request.sample, pixels, request.width,
                                        request.height, request.captured_ms, cancelled);
#endif
            else
                throw std::runtime_error("Unsupported worker request");
            cancellation(cancelled);
            if(request.kind != ipc::Kind::scene && request.kind != ipc::Kind::scene_preview) {
                payload = Json::to_cbor(packet);
                packet = Json(); // Release the large binary/metadata JSON before compression.
                payload = encode_packet(std::move(payload), {}, cancelled);
            }
            static_assert(packet_transport_limit == ipc::bulk_capacity);
            checked_size(payload.size(), ipc::bulk_capacity);
            reply.bytes = unsigned(payload.size());
            reply.crc = crc32(payload);
            reply.success = 1;
        } catch (const std::exception &e) {
            std::strncpy(reply.error, e.what(), sizeof(reply.error) - 1);
        }
        if (cancelled()) {
            // A new generation may still name the same map. Never retain a
            // partially enriched Scene and append its connections on retry.
            if (scene && !scene->navigation_ready) scene.reset();
            continue;
        }
        while (InterlockedCompareExchange(&shared->response_pending, 0, 0)) {
            if (cancelled())
                break;
            WaitForSingleObject(command, 25);
        }
        if (cancelled())
            continue;
        std::copy(payload.begin(), payload.end(), shared->bulk.begin());
        shared->response = reply;
        MemoryBarrier();
        InterlockedExchange(&shared->response_pending, 1);
        SetEvent(response);
    }
}
} // namespace endfield_map::assets
