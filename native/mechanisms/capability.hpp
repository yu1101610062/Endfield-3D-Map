#pragma once
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace endfield_map::mechanisms {
// Asset evidence, not a template-name hint. A declaration cannot grant runtime
// state by itself; component identity and the named decoder must both agree.
struct Capability {
    unsigned schema = 1;
    std::string behavior, component, semantic, source;
    std::string runtime = "none"; // navigation, inspection, none
    bool verified = false;
    std::vector<std::string> unknown;
    nlohmann::json predicates = nlohmann::json::object();
    nlohmann::json effects = nlohmann::json::array();
    nlohmann::json evidence = nlohmann::json::object();
};
void to_json(nlohmann::json &, const Capability &);
void from_json(const nlohmann::json &, Capability &);
// Small native-behaviour decoder registry. No template ids or UI kinds occur
// here. Unrecognized components still retain their raw capability declaration.
std::string_view component_semantic(std::string_view component);
Capability component_capability(std::string_view component, std::string source = {});
bool usable_declaration(const Capability &);
bool needs_runtime(const Capability &);
bool has_semantic(std::span<const Capability>, std::string_view semantic);
bool has_behavior(std::span<const Capability>, std::string_view behavior);
// Exact runtime components whose own trigger/action bindings can provide a
// player operation. Effect normalizers use this same component as entry_component.
std::vector<std::string> interaction_entry_components(std::span<const Capability>);
} // namespace endfield_map::mechanisms
