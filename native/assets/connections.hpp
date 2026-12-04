#pragma once
#include "scene.hpp"

namespace endfield_map::assets {
unsigned interactive_model_reference(View, unsigned root, unsigned id);
// Read only the selected scene's authored links. Never infer activation from template defaults.
using AssetResolver = std::function<BundleFiles(const std::string &)>;
void load_connections(Scene &, const std::map<std::string, FileEntry> &, const Cancel & = {},
                      const AssetResolver & = {});
} // namespace endfield_map::assets
