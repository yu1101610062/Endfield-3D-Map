#pragma once
#include "assets/scene.hpp"
#include <optional>

namespace endfield_map::mechanisms::authoring {
using Id = std::uint64_t;
using assets::Json;
// Keep the serialized value as well as its decoded meaning. A missing string
// page or an unknown value type must not silently become a default value.
struct Atom {
    Id bits = 0;
    unsigned string_index = 0;
    std::optional<std::string> text;
};
struct Property {
    std::string key, source, layer = "instance-component";
    unsigned component = 0, type = 0;
    std::vector<Atom> values;
    std::optional<unsigned> key_index;
};
using Properties = std::vector<Property>;
using Lookup = std::function<std::string(unsigned)>;
Properties read_properties(assets::Cursor &, const Lookup &, std::string source,
                           unsigned component, std::string layer = "instance-component");
void to_json(Json &, const Property &);
// Returns no value for conflicting component values. Never take whichever
// component happened to be serialized last. Empty lists are real overrides.
const Property *unique(const Properties &, std::string_view key);
std::vector<Id> targets(const Properties &);
std::vector<assets::Point> points(const Properties &, std::string_view key);
std::optional<Id> integer(const Properties &, std::string_view key);
Json relations(Id source, const Properties &);
Json conditions(const Properties &);
// Diagnostic hint only: e.g. target_position is also used by collectible
// spawners. A hint must NEVER select a traversal adapter or emit a route.
std::string movement_hint(std::string fallback, const Properties &);
// Stable scene-local key for a script slot. This is NOT an engine entity ID.
// Actual IDs are resolved afresh by the read-only EntityManager getter.
Id script_key(Id script, unsigned slot);
Id marker_key(const Json &);
} // namespace endfield_map::mechanisms::authoring
