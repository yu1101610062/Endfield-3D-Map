#pragma once
#include "auto_camera/terrain.hpp"
#include "assets/binary.hpp"
#include <memory>
namespace endfield_map::navigation {
// Original loader trampolines keep the internal compute device outside the
// presentation hooks' swapchain bookkeeping and renderer destruction locks.
void set_gpu_vulkan_loader(void *instance_proc, void *device_proc, void *create_instance);
struct CollisionRay {
    assets::Point a;
    float pad0 = 0;
    assets::Point b;
    float pad1 = 0;
};
struct GpuCollisionStats {
    std::uint64_t rays = 0, batches = 0, bytes = 0;
    double gpu_ms = 0, wait_ms = 0, max_batch_ms = 0;
    std::string device;
};
// Owns an independent compute queue, used only by the navigation worker.
// Every dispatch is bounded; no render-thread wait, no game-device resource access.
class GpuCollision {
  public:
    GpuCollision();
    ~GpuCollision();
    void upload(std::span<const auto_camera::Terrain::ComputeNode>,
                std::span<const auto_camera::Terrain::ComputeTriangle>, const assets::Cancel &);
    std::vector<std::uint32_t> trace(std::span<const CollisionRay>, const assets::Cancel &);
    const GpuCollisionStats &stats() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace endfield_map::navigation
