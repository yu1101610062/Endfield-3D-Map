#pragma once
#include "scene.hpp"
namespace endfield_map::assets {
// A verified assignment to a dynamic object's model facts. The source-format
// decoder establishes action semantics; geometry projection never guesses them
// from a template name, entity reference, or a conventional state value.
struct OperationEffect {
    std::uint64_t source=0,target=0;
    Json conditions=Json::object(),facts=Json::object(),references=Json::object();
    bool reversible=true;
};
std::vector<OperationEffect> operation_effects(const Json &graph,const Json &inventory,
                                               const Json &source_config,Json &diagnostics);
}
