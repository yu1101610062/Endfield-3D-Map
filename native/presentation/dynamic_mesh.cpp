#include "dynamic_mesh.hpp"
#include "mechanisms/active_supports.hpp"
#include <cmath>

namespace endfield_map::presentation {
std::shared_ptr<const SceneVisual> compose_scene_visual(
    std::shared_ptr<const SceneData> scene, const mechanisms::Snapshot *snapshot,
    std::shared_ptr<const SceneVisual> previous) {
    if (!scene)
        return {};
    std::vector<std::uint64_t> active;
    if (scene->navigation) {
        const auto &nav = *scene->navigation;
        active = mechanisms::active_support_ids(nav.id, nav.generation, nav.supports, snapshot);
    }
    if (previous && previous->scene == scene && previous->active_supports == active)
        return previous;
    auto result = std::make_shared<SceneVisual>();
    result->scene = scene;
    result->active_supports = std::move(active);
    result->mesh = std::shared_ptr<const assets::RenderMesh>(scene, &scene->mesh);
    if (result->active_supports.empty())
        return result;

    assets::Geometry geometry;
    for (const auto &patch : scene->navigation->supports) {
        if(patch.provenance.value("navigation_only",false))continue;
        if (!std::binary_search(result->active_supports.begin(), result->active_supports.end(), patch.id))
            continue;
        for (const auto &face : patch.faces) {
            if (face.count < 3 || face.count > face.points.size() ||
                !std::all_of(face.points.begin(), face.points.begin() + face.count, [](auto p) {
                    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
                }))
                continue;
            const auto owner = unsigned(geometry.faces.size());
            geometry.faces.push_back({{face.points.begin(), face.points.begin() + face.count}, face.area});
            for (unsigned i = 1; i + 1 < face.count; ++i) {
                geometry.triangles.insert(geometry.triangles.end(),
                                          {face.points[0], face.points[i], face.points[i + 1]});
                geometry.triangle_faces.push_back(owner);
            }
        }
    }
    result->support_faces = geometry.faces.size();
    if (geometry.faces.empty())
        return result;
    auto dynamic = assets::make_mesh(geometry);
    auto mesh = std::make_shared<assets::RenderMesh>(scene->mesh);
    if (mesh->triangles.empty()) {
        mesh->low = dynamic.low;
        mesh->high = dynamic.high;
    } else {
        mesh->low = {std::min(mesh->low.x, dynamic.low.x), std::min(mesh->low.y, dynamic.low.y),
                     std::min(mesh->low.z, dynamic.low.z)};
        mesh->high = {std::max(mesh->high.x, dynamic.high.x), std::max(mesh->high.y, dynamic.high.y),
                      std::max(mesh->high.z, dynamic.high.z)};
    }
    // One depth buffer for permanent and dynamic surfaces, in both views.
    mesh->triangles.insert(mesh->triangles.end(), dynamic.triangles.begin(), dynamic.triangles.end());
    mesh->lines.insert(mesh->lines.end(), dynamic.lines.begin(), dynamic.lines.end());
    mesh->sides.insert(mesh->sides.end(), dynamic.sides.begin(), dynamic.sides.end());
    result->mesh = std::move(mesh);
    return result;
}
} // namespace endfield_map::presentation
