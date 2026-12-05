#pragma once
#include "scene.hpp"

namespace endfield_map::assets {
unsigned interactive_model_reference(View, unsigned root, unsigned id);
struct PlatformSpline {
    unsigned id = 0;
    bool closed = false;
    // Game-native LevelSpline TRS: Euler rotation then anchor translation;
    // neither entity initial position nor scale is added to these root poses.
    Point anchor{}, rotation{};
    std::vector<Point> points;
};
PlatformSpline platform_spline(View partition, unsigned id);
// MovableBase with NeedStepEvent/IgnoreFollow still has physical support.
// Other flags need separate semantics; no unsafe flags are masked out.
bool supported_platform_mesh_flags(unsigned flags);
// Complete body is already in the first selected state's WORLD pose. This
// emits numbered poses only; configuration binding supplies directed travel.
// Only the explicit carrier mesh supplies decks; other solid body meshes remain
// obstacles and must not acquire standing/move-follow behavior.
Connection manual_platform_poses(std::uint64_t source, const std::vector<Point> &knots,
                                 int first_state, int last_state, std::vector<Point> collision,
                                 const std::vector<Point> &standing_collision);
// Read only the selected scene's authored links. Never infer activation from template defaults.
using AssetResolver = std::function<BundleFiles(const std::string &)>;
using AssetDependencyResolver = std::function<BundleFiles(const std::string &, const std::string &)>;
void load_connections(Scene &, const std::map<std::string, FileEntry> &, const Cancel & = {},
                      const AssetResolver & = {}, const Json &models = Json::object(),
                      const AssetDependencyResolver & = {});
} // namespace endfield_map::assets
