#include "authoring.hpp"
#include <bit>
#include <charconv>
#include <cmath>
#include <set>

namespace endfield_map::mechanisms::authoring {
namespace {
bool equal(const Property &a, const Property &b) {
    if (a.type != b.type || a.values.size() != b.values.size()) return false;
    for (size_t i = 0; i < a.values.size(); ++i)
        if (a.values[i].bits != b.values[i].bits || a.values[i].string_index != b.values[i].string_index)
            return false;
    return true;
}
int priority(const Property &p) {
    return p.layer == "runtime" ? 4 : p.layer.starts_with("instance") ? 3 :
           p.layer == "variant" ? 2 : p.layer == "template" ? 1 : 0;
}
bool shadowed(const Property &p, const Properties &all) {
    for (const auto &other : all)
        if (p.key == other.key && p.component == other.component && priority(other) > priority(p))
            return true;
    return false;
}
Id id(const Json &value) {
    if (value.is_number_unsigned()) return value.get<Id>();
    if (value.is_number_integer()) return value.get<std::int64_t>() > 0 ? value.get<Id>() : 0;
    if (!value.is_string()) return 0;
    const auto &s = value.get_ref<const std::string &>();
    Id result = 0;
    auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), result);
    return error == std::errc{} && end == s.data() + s.size() ? result : 0;
}
}
Properties read_properties(assets::Cursor &r, const Lookup &lookup, std::string source,
                           unsigned component, std::string layer) {
    Properties result;
    const auto count = assets::checked_size(r.get<unsigned>(), 256);
    for (size_t i = 0; i < count; ++i) {
        assets::require(r.get<std::uint8_t>() == 2, "Unknown property record");
        Property p;
        p.key_index = r.get<unsigned>();
        // Null/empty pool keys are serialized in unused temporary properties.
        // Preserve their token, but never turn them into an actionable name.
        if (*p.key_index != UINT32_MAX && *p.key_index != UINT32_MAX-1)
            p.key = lookup(*p.key_index);
        p.source = source; p.layer = layer; p.component = component;
        assets::require(r.get<std::uint8_t>() == 2, "Unknown property value record");
        p.type = r.get<unsigned>();
        auto n = assets::checked_size(r.get<unsigned>(), 65536);
        assets::require(n <= (r.data.size()-r.pos)/13, "Truncated property atoms");
        for (size_t j = 0; j < n; ++j) {
            assets::require(r.get<std::uint8_t>() == 2, "Unknown property atom");
            Atom a{r.get<Id>(), r.get<unsigned>()};
            // ParamRealType.String = 7, StringList = 8. Model names use the
            // scalar form; resolving only lists silently lost their prefab.
            if ((p.type == 7 || p.type == 8) && a.string_index && a.string_index != 0xffffffffu) {
                try { a.text = lookup(a.string_index); } catch (const std::exception &) {}
            }
            p.values.push_back(std::move(a));
        }
        result.push_back(std::move(p));
    }
    return result;
}
void to_json(Json &j, const Property &p) {
    j = {{"key", p.key}, {"type", p.type}, {"component", p.component},
         {"source", p.source}, {"layer", p.layer}, {"values", Json::array()}};
    if (p.key_index) j["key_index"] = *p.key_index;
    for (const auto &a : p.values) {
        Json value = {{"bits", a.bits}, {"string_index", a.string_index}};
        if (p.type == 7 || p.type == 8) value["text"] = a.text ? Json(*a.text) : Json();
        if (p.type == 5 || p.type == 11 || p.type == 12) {
            auto f = std::bit_cast<float>(std::uint32_t(a.bits));
            value["number"] = std::isfinite(f) ? Json(f) : Json();
        }
        j["values"].push_back(std::move(value));
    }
}
const Property *unique(const Properties &all, std::string_view key) {
    const Property *selected = nullptr;
    for (const auto &p : all) {
        if (p.key != key || shadowed(p, all)) continue;
        if (selected && !equal(*selected, p)) return nullptr;
        selected = &p;
    }
    return selected;
}
std::optional<Id> integer(const Properties &all, std::string_view key) {
    auto p = unique(all, key);
    if (!p || p->type != 3 || p->values.size() != 1) return {};
    return p->values[0].bits;
}
std::vector<Id> targets(const Properties &all) {
    std::set<Id> result;
    for (const auto &p : all) {
        if (shadowed(p, all) ||
            !((p.key == "target" && p.type == 13 && p.values.size() == 1) ||
              ((p.key == "target_list" || p.key == "targetEntities") && p.type == 14))) continue;
        // A contradictory override of this same component cannot prove a link.
        bool conflict = false;
        for (const auto &q : all)
            if (q.key == p.key && q.component == p.component && !shadowed(q, all) && !equal(p, q))
                conflict = true;
        if (conflict) continue;
        for (const auto &a : p.values)
            if (a.bits && a.bits != UINT64_MAX) result.insert(a.bits);
    }
    return {result.begin(), result.end()};
}
std::vector<assets::Point> points(const Properties &all, std::string_view key) {
    auto p = unique(all, key);
    if (!p || !((p->type == 11 && p->values.size() == 3) ||
                (p->type == 12 && p->values.size() % 3 == 0))) return {};
    std::vector<assets::Point> result;
    auto number = [&](size_t i) { return std::bit_cast<float>(std::uint32_t(p->values[i].bits)); };
    for (size_t i = 0; i < p->values.size(); i += 3) {
        assets::Point v{number(i), number(i + 1), number(i + 2)};
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) return {};
        result.push_back(v);
    }
    return result;
}
Json conditions(const Properties &all) {
    Json out = Json::object();
    for (auto key : {"target_state", "is_locked", "is_do_once", "delay", "use_count_down", "submit_id"}) {
        bool exists = false;
        for (const auto &p : all) exists |= p.key == key;
        if (!exists) continue;
        auto p = unique(all, key);
        out[key] = p ? Json(*p) : Json{{"conflict", true}};
    }
    return out;
}
std::string movement_hint(std::string fallback, const Properties &all) {
    if (fallback != "device" && fallback != "puzzle") return fallback;
    std::set<std::string> candidates;
    if (points(all, "rope_end_pos").size() == 1 && !targets(all).empty()) candidates.insert("rope");
    if (points(all, "position_list").size() >= 2) candidates.insert("lift");
    if (points(all, "target_position").size() == 1) candidates.insert("jump");
    if (integer(all, "spline_id") && integer(all, "curve_target_index")) candidates.insert("platform");
    return candidates.size() == 1 ? *candidates.begin() : fallback;
}
Json relations(Id source, const Properties &all) {
    Json out = Json::array();
    auto accepted = targets(all);
    for (const auto &p : all) {
        if (shadowed(p, all)) continue;
        if (p.type == 13 || p.type == 14) {
            for (const auto &a : p.values) {
                if (!a.bits || a.bits == UINT64_MAX) continue;
                bool target = (p.key == "target" || p.key == "target_list" || p.key == "targetEntities") &&
                              std::find(accepted.begin(), accepted.end(), a.bits) != accepted.end();
                out.push_back({{"source", source}, {"target", a.bits}, {"relation", "entity-reference"},
                               {"control_candidate", target}, {"property", p.key},
                               {"component", p.component}, {"layer", p.layer}, {"file", p.source}});
            }
        } else if ((p.type == 7 || p.type == 8) && p.key.starts_with("level_event_id_")) {
            auto suffix = p.key.substr(std::string("level_event_id_").size());
            auto enabled = unique(all, "use_level_event_" + suffix);
            // Keep the event even when disabled or unresolved; never infer its recipient.
            for (const auto &a : p.values)
                out.push_back({{"source", source}, {"relation", "event"}, {"property", p.key},
                               {"event", a.text ? Json(*a.text) : Json()}, {"string_index", a.string_index},
                               {"enabled", enabled && (enabled->type == 1 || enabled->type == 2) && enabled->values.size() == 1
                                                ? Json(enabled->values[0].bits == 1) : Json()},
                               {"component", p.component}, {"layer", p.layer}, {"file", p.source}});
        } else if (p.key == "dynamic_entity_id" && p.type == 26 && p.values.size() == 1) {
            // UInt64 (26) is not itself a dynamic-entity type. This meaning
            // comes from the property contract, not from the integer width.
            const auto value = p.values.front().bits;
            if (value && value != UINT64_MAX)
                out.push_back({{"source", source}, {"target", value},
                    {"relation", "dynamic-entity-reference"}, {"target_namespace", "dynamic-streaming"},
                    {"control_candidate", false},
                    {"property", p.key}, {"component", p.component}, {"layer", p.layer}, {"file", p.source}});
        } else if ((p.key == "model_id" && p.type == 7) ||
                   (p.key == "related_map_var_list" && p.type == 8)) {
            for (const auto &a : p.values)
                out.push_back({{"source", source},
                    {"relation", p.key == "model_id" ? "model-reference" : "map-var-reference"},
                    {"value", a.text ? Json(*a.text) : Json()}, {"string_index", a.string_index},
                    {"control_candidate", false}, {"property", p.key},
                    {"component", p.component}, {"layer", p.layer}, {"file", p.source}});
        }
    }
    return out;
}
Id script_key(Id script, unsigned slot) {
    if (!script) return 0;
    Id hash = 14695981039346656037ull;
    for (unsigned i = 0; i < 12; ++i) {
        hash ^= i < 8 ? (script >> (8 * i)) & 255 : (Id(slot) >> (8 * (i - 8))) & 255;
        hash *= 1099511628211ull;
    }
    return hash | (Id(1) << 63);
}
Id marker_key(const Json &m) {
    auto fixed = id(m.value("entity_id", Json()));
    if (fixed) return fixed < (Id(1) << 63) ? fixed : 0;
    if (!m.contains("script_id") || !m.contains("slot_id")) return 0;
    auto script = id(m["script_id"]), slot = id(m["slot_id"]);
    // Slot zero is valid; invalid text must not be silently mapped to it.
    if (!m["slot_id"].is_number_unsigned() || slot > UINT32_MAX) return 0;
    return script_key(script, unsigned(slot));
}
} // namespace endfield_map::mechanisms::authoring
