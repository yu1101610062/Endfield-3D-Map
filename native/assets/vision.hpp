#pragma once
#include "scene.hpp"
#include "sample_state.hpp"
#include <memory>
namespace endfield_map::assets {
class VisualTier {
    struct Impl;
    std::unique_ptr<Impl> impl;

  public:
    VisualTier();
    ~VisualTier();
    Json observe(Installation &, const Scene &, const SampleState &, View rgba, unsigned width,
                 unsigned height, std::uint64_t captured_ms, const Cancel &);
};
} // namespace endfield_map::assets
