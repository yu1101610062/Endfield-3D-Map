#include "gpu_collision.hpp"
namespace endfield_map::navigation {
void set_gpu_vulkan_loader(void *, void *, void *) {}
struct GpuCollision::Impl {};
GpuCollision::GpuCollision() {
    throw std::runtime_error("GPU compute not built");
}
GpuCollision::~GpuCollision() = default;
void GpuCollision::upload(std::span<const auto_camera::Terrain::ComputeNode>,
                          std::span<const auto_camera::Terrain::ComputeTriangle>, const assets::Cancel &) {}
std::vector<std::uint32_t> GpuCollision::trace(std::span<const CollisionRay>, const assets::Cancel &) {
    throw std::runtime_error("GPU compute not built");
}
const GpuCollisionStats &GpuCollision::stats() const {
    static GpuCollisionStats empty;
    return empty;
}
} // namespace endfield_map::navigation
