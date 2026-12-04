#include "worker.hpp"
#include <chrono>

namespace endfield_map::auto_camera {
Worker::~Worker() {
    {
        std::lock_guard lock(mutex);
        stopping = true;
    }
    wake.notify_one();
    if (background.joinable())
        background.join();
}
void Worker::reset() {
    std::lock_guard lock(mutex);
    ++epoch;
    latest.reset();
    result.reset();
    dirty = true;
    wake.notify_one();
}
std::optional<Worker::Result> Worker::submit(std::shared_ptr<const assets::RenderMesh> mesh, Point player,
                                             std::uint64_t ms, Viewport view, Shot seed) {
    std::lock_guard lock(mutex);
    if (!latest || latest->mesh != mesh) {
        ++epoch;
        result.reset();
    }
    if (latest && latest->view != view)
        result.reset();
    if (!latest || latest->mesh != mesh || latest->ms != ms || latest->view != view) {
        latest = Input{std::move(mesh), player, ms, epoch, view, seed};
        dirty = true;
        if (!background.joinable())
            background = std::thread(&Worker::run, this);
        wake.notify_one();
    }
    if (ms < result_ms || ms - result_ms > 750 || length(sub(player, result_origin)) > 22)
        return {};
    return result;
}
void Worker::run() {
    std::weak_ptr<const assets::RenderMesh> owner;
    std::unique_ptr<Terrain> terrain;
    Planner planner;
    std::shared_ptr<const FloorPatch> floor;
    std::uint64_t current_epoch = 0;
    for (;;) {
        std::optional<Input> request;
        {
            std::unique_lock lock(mutex);
            wake.wait(lock, [&] { return dirty || stopping; });
            if (stopping)
                return;
            request = latest;
            dirty = false;
        }
        if (!request) {
            floor.reset();
            if (owner.expired())
                terrain.reset();
            continue;
        }
        auto &r = *request;
        auto retry_later = [&] {
            terrain.reset();
            current_epoch = 0;
            std::unique_lock lock(mutex);
            if (epoch != r.epoch)
                return;
            result.reset();
            // Coalesce incoming samples during memory pressure. Reset, a new
            // scene or destruction should still wake the worker immediately.
            wake.wait_for(lock, std::chrono::seconds(1), [&] { return stopping || epoch != r.epoch; });
            dirty = true;
        };
        if (!terrain || owner.lock() != r.mesh) {
            owner = r.mesh;
            try {
                terrain = std::make_unique<Terrain>(r.mesh->triangles, r.mesh->sides);
            } catch (const std::bad_alloc &) {
                retry_later();
                continue;
            }
            // Index construction can span several position updates. Start at the latest position.
            std::lock_guard lock(mutex);
            if (stopping)
                return;
            if (!latest || latest->epoch != r.epoch)
                continue;
            r = *latest;
            dirty = false;
        }
        if (current_epoch != r.epoch) {
            floor.reset();
            planner = Planner(r.seed);
            current_epoch = r.epoch;
        }
        Shot shot;
        std::shared_ptr<const FloorColumn> column;
        try {
            shot = planner.update(*terrain, r.player, double(r.ms) * .001, r.view, r.seed);
            column = std::make_shared<FloorColumn>(terrain->floor_column(r.player));
            auto feet = planner.ground();
            if (!feet)
                floor.reset();
            else if (!floor || !floor->covers(feet))
                floor = std::make_shared<FloorPatch>(terrain->floor_patch(feet));
        } catch (const std::bad_alloc &) {
            retry_later();
            continue;
        }
        std::lock_guard lock(mutex);
        if (epoch == r.epoch && latest && latest->view == r.view) {
            result = Result{shot, floor, std::move(column)};
            result_ms = r.ms;
            result_origin = r.player;
        }
    }
}
} // namespace endfield_map::auto_camera
