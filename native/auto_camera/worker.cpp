#include "worker.hpp"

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
std::optional<Shot> Worker::submit(std::shared_ptr<const assets::RenderMesh> mesh, Point player,
                                   std::uint64_t ms, Viewport view, Shot seed) {
    std::lock_guard lock(mutex);
    if (!latest || latest->mesh != mesh) {
        ++epoch;
        result.reset();
    }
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
            if (owner.expired())
                terrain.reset();
            continue;
        }
        auto &r = *request;
        if (owner.lock() != r.mesh) {
            owner = r.mesh;
            try {
                terrain = std::make_unique<Terrain>(r.mesh->triangles, r.mesh->sides);
            } catch (const std::bad_alloc &) {
                // Keep the displayed view usable under memory pressure. Retry on the next mesh.
                terrain.reset();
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
        if (!terrain)
            continue;
        if (current_epoch != r.epoch) {
            planner = Planner(r.seed);
            current_epoch = r.epoch;
        }
        Shot shot;
        try {
            shot = planner.update(*terrain, r.player, double(r.ms) * .001, r.view);
        } catch (const std::bad_alloc &) {
            terrain.reset();
            continue;
        }
        std::lock_guard lock(mutex);
        if (epoch == r.epoch) {
            result = shot;
            result_ms = r.ms;
            result_origin = r.player;
        }
    }
}
} // namespace endfield_map::auto_camera
