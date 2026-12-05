#pragma once
#include "scene.hpp"
#include "mechanisms/authoring.hpp"
#include "mechanisms/capability.hpp"

namespace endfield_map::assets {
struct InteractiveComponent {
    unsigned union_tag = 0;
    std::optional<unsigned> component_index;
    std::string data_type, component, key;
    mechanisms::authoring::Properties properties;
    Json fields = Json::object(), evidence = Json::object();
};
struct InteractiveCapabilities {
    unsigned model = 0;
    float model_scale = 1;
    bool complete = false;
    std::vector<InteractiveComponent> components;
    std::vector<mechanisms::Capability> capabilities;
    std::vector<std::string> unknowns;
    mechanisms::authoring::Properties entity_properties;
    Json inventory = Json::array(), global_properties = Json::object();
};
// This is a versioned wire schema of actual registered component types, not a
// map/template-name classification. Unrecognized bytes retain an exact offset.
unsigned interactive_schema_resource_version();
Json interactive_schema_identity();
Json read_interactive_wire(View, const mechanisms::authoring::Lookup &, bool variant = false);
Json read_interactive_instance_wire(View, const mechanisms::authoring::Lookup &);
Json read_interactive_script_wire(View, const mechanisms::authoring::Lookup &);
// A LevelData container embeds this record; _bytes is its exact typed length.
Json read_interactive_script_brief_wire(View, const mechanisms::authoring::Lookup &);
InteractiveCapabilities interactive_capabilities(View bytes, unsigned root, unsigned variant,
    const mechanisms::authoring::Lookup &, const mechanisms::authoring::Properties &instance,
    std::string source, unsigned resource_version);
// Retrieve ONLY one actual component's merged property scope. Conflicting
// components are never collapsed into the fictitious component zero.
const InteractiveComponent *component_with_semantic(const InteractiveCapabilities &, std::string_view);
bool capability_behavior(const InteractiveCapabilities &, std::string_view);
bool capability_semantic(const InteractiveCapabilities &, std::string_view);
// Native property ownership is part of the behavior contract. In particular,
// JumpMachine's destination is entity-level, whereas free_jump is component-level.
std::vector<Point> launch_destinations(const InteractiveCapabilities &, const InteractiveComponent &,
                                       std::string &unknown);
struct LiftCallBinding { std::uint64_t target=0;size_t floor=0; };
// Native LifterButton component scope and its exact missing-floor default.
// This is lift access metadata, not an action that opens arbitrary targets.
std::optional<LiftCallBinding> lift_call_binding(const InteractiveComponent &,std::string &unknown);
} // namespace endfield_map::assets
