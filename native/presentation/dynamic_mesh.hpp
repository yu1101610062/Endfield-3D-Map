#pragma once
#include "state.hpp"

namespace endfield_map::presentation {
// Called on the external display's maintenance thread. An unchanged active
// set retains the mesh pointer, raster cache and camera terrain index.
std::shared_ptr<const SceneVisual> compose_scene_visual(
    std::shared_ptr<const SceneData>, const mechanisms::Snapshot *,
    std::shared_ptr<const SceneVisual> previous = {});
} // namespace endfield_map::presentation
