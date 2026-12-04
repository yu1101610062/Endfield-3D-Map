#include "connections.hpp"
#include "bridges.hpp"
#include <charconv>
#include <cmath>
#include <unordered_map>

namespace endfield_map::assets {
unsigned interactive_model_reference(View bytes, unsigned root, unsigned id) {
    Cursor r(bytes);
    require(r.get<std::uint8_t>() == 26 && r.get<unsigned>() == root, "Unsupported interactive model layout");
    r.skip(4);
    require(r.get<unsigned>() == root, "Interactive base template mismatch");
    unsigned model = 0;
    if (id == root) {
        // The prefix contains an authored hash list. Its length varies by
        // template (e.g. Wuling bridges carry three entries, rainbow zero).
        r.seek(13);
        auto hashes = checked_size(r.get<unsigned>(), 4096);
        r.seek(32 + 4 * hashes);
        model = r.get<unsigned>();
    } else {
        // Known optional model-override record, validated on both field
        // tags and its referenced template. Unsupported variants are omitted.
        for (size_t i = 13; i + 92 <= bytes.size(); ++i) {
            Cursor v(View(bytes).subspan(i, 92));
            if (v.get<unsigned>() != id || v.get<unsigned>() != 14)
                continue;
            v.seek(70);
            if (v.get<std::uint8_t>() != 2 || v.get<std::uint8_t>() != 1)
                continue;
            auto candidate = v.get<unsigned>();
            // The next optional field starts with tag 2, followed by its
            // own presence/value bytes; it is not a UInt32 constant 2.
            if (v.get<std::uint8_t>() != 2)
                continue;
            require(!model, "Ambiguous interactive model override");
            model = candidate;
        }
    }
    require(model, "Interactive model not resolved");
    return model;
}
namespace {
using Id = std::uint64_t;
bool valid(Point p) {
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}
float distance(Point a, Point b) {
    return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
}
Point point(const Json &j) {
    Point p{j.at(0), j.at(1), j.at(2)};
    require(valid(p), "Invalid connection coordinate");
    return p;
}
Point point(Cursor &c) {
    return {c.get<float>(), c.get<float>(), c.get<float>()};
}
Json coordinates(Point p) {
    return Json::array({p.x, p.y, p.z});
}

// Property names and template indices change between resource builds. Resolve
// them through the installation's own indexed string pages, only as needed.
struct Names {
    const std::map<std::string, FileEntry> &files;
    std::map<unsigned, Bytes> pages;
    std::string lookup(unsigned index) {
        constexpr unsigned page_size = 4000;
        unsigned page = index / page_size, slot = index % page_size;
        auto [it, first] = pages.try_emplace(page);
        if (first) {
            const auto name = "Data/Json/StringPool/StringPool" + std::to_string(page) + ".byte";
            auto raw = files.at(name).read();
            Cursor h(raw);
            if (!page)
                h.skip(4);
            require(h.text(4) == "USPC" && h.get<unsigned>() == 1 && h.get<unsigned>() == 1,
                    "Unknown string page");
            auto count = h.get<unsigned>();
            auto size = checked_size(h.get<unsigned>(), 4 * 1024 * 1024);
            auto packed = h.get<unsigned>();
            auto decoded = lz4_decode(h.take(packed), size);
            require(count <= page_size && Cursor(decoded).get<unsigned>() == count,
                    "Invalid string page size");
            it->second = std::move(decoded);
        }
        Cursor r(it->second);
        auto count = r.get<unsigned>();
        require(slot < count, "String slot out of range");
        r.skip(slot * 4);
        auto offset = r.get<unsigned>();
        r.seek(4 + 4 * size_t(count) + offset);
        return r.text(checked_size(r.get<unsigned>(), 4096));
    }
};
struct Device {
    std::string name, kind;
    Point position;
    std::vector<Point> path;
    std::vector<Id> targets;
    std::optional<size_t> stop;
    std::optional<unsigned> spline;
    Point rotation{}, scale{1, 1, 1};
};
// Resolve a template through the installed interactive table and its model
// override record. No length, point ID or map coordinate is inferred from a name.
struct BridgeModels {
    Names &names;
    const std::map<std::string, FileEntry> &files;
    std::map<unsigned, unsigned> roots;
    std::map<unsigned, std::string> paths;
    std::map<unsigned, Bytes> data;
    std::map<std::string, unsigned> ids;
    BridgeModels(Names &n, const std::map<std::string, FileEntry> &f) : names(n), files(f) {
        auto bytes = files.at("Data/Json/Interactive/InteractiveTable.json").read();
        Cursor r(bytes);
        require(r.get<std::uint8_t>() == 2, "Unknown interactive table");
        auto count = checked_size(r.get<unsigned>(), 10000);
        for (size_t i = 0; i < count; ++i) {
            auto id = r.get<unsigned>(), path = r.get<unsigned>();
            paths[id] = names.lookup(path);
        }
        count = checked_size(r.get<unsigned>(), 20000);
        for (size_t i = 0; i < count; ++i) {
            auto id = r.get<unsigned>();
            require(r.get<std::uint8_t>() == 1, "Unknown interactive template reference");
            roots[id] = r.get<unsigned>();
            ids[names.lookup(id)] = id;
        }
        require(r.pos == bytes.size(), "Trailing interactive table data");
    }
    std::string model(const std::string &name) {
        auto id = ids.at(name), root = roots.at(id);
        auto [it, fresh] = data.try_emplace(root);
        if (fresh)
            it->second = files.at(paths.at(root)).read();
        auto &bytes = it->second;
        auto model = interactive_model_reference(bytes, root, id);
        auto result = names.lookup(model);
        require(result.starts_with("int_") && result.ends_with("_postmodel") &&
                    result.find_first_not_of(
                        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == result.npos,
                "Unsupported dynamic bridge model");
        return "assets/beyond/dynamicassets/gameplay/interactives/postmodels/" + result + ".prefab";
    }
};
void properties(Cursor &r, Names &names, Device &d) {
    auto count = checked_size(r.get<unsigned>(), 256);
    for (size_t i = 0; i < count; ++i) {
        require(r.get<std::uint8_t>() == 2, "Unknown property format");
        auto key = names.lookup(r.get<unsigned>());
        require(r.get<std::uint8_t>() == 2, "Unknown value format");
        auto type = r.get<unsigned>();
        auto n = checked_size(r.get<unsigned>(), 512);
        std::vector<Id> values;
        for (size_t j = 0; j < n; ++j) {
            require(r.get<std::uint8_t>() == 2, "Unknown property element");
            values.push_back(r.get<Id>());
            r.skip(4); // optional string reference
        }
        if (!n)
            continue;
        if ((key == "target" && type == 13 && n == 1) || (key == "target_list" && type == 14))
            d.targets = std::move(values);
        else if (key == "target_state" && type == 3 && n == 1)
            d.stop = checked_size(values[0], 255);
        else if (key == "spline_id" && type == 3 && n == 1)
            d.spline = static_cast<unsigned>(values[0]);
        else if ((type == 11 && n == 3 &&
                  ((key == "target_position" && d.kind == "jump") ||
                   (key == "rope_end_pos" && d.kind == "rope"))) ||
                 (type == 12 && key == "position_list" && d.kind == "lift" && n % 3 == 0)) {
            auto number = [&](size_t j) { return std::bit_cast<float>(std::uint32_t(values[j])); };
            d.path.clear();
            for (size_t j = 0; j < n; j += 3) {
                Point p{number(j), number(j + 1), number(j + 2)};
                require(valid(p) && distance(p, d.position) < 2000, "Invalid route coordinate");
                d.path.push_back(p);
            }
        }
    }
}

// A spline belongs to a sub-level, so the same spline ID in another partition
// must not be considered. Only accept unrotated, straight waypoint segments.
std::vector<Point> platform_path(View bytes, const Device &device) {
    constexpr size_t stride = 56;
    if (!device.spline)
        return {};
    for (size_t i = 0; i + 18 + 2 * stride + 28 <= bytes.size(); ++i) {
        if (bytes[i] != 7 || bytes[i + 1] != 1)
            continue;
        Cursor r(bytes.subspan(i + 2));
        if (r.get<unsigned>() != 0 || r.get<unsigned>() != 1 || r.get<float>() != 1.f)
            continue;
        auto count = r.get<unsigned>();
        if (count < 2 || count > 64 || r.pos + count * stride + 28 > r.data.size())
            continue;
        auto knots = r.take(count * stride);
        auto anchor = point(r), rotation = point(r);
        if (r.get<unsigned>() != *device.spline || !valid(anchor) || !valid(rotation) ||
            distance(rotation, {}) > .001f || distance(anchor, device.position) > 1)
            continue;
        std::vector<Point> points;
        for (unsigned j = 0; j < count; ++j) {
            Cursor k(knots.subspan(j * stride, stride));
            Point p = point(k), in = point(k), out = point(k);
            if (!valid(p) || !valid(in) || !valid(out) || distance(in, {}) > .001f ||
                distance(out, {}) > .001f || distance(p, {}) > 2000)
                return {};
            points.push_back({anchor.x + p.x, anchor.y + p.y, anchor.z + p.z});
        }
        return points;
    }
    return {};
}

using Devices = std::map<Id, Device>;
void partition(View bytes, Names &names, const std::unordered_map<Id, const Json *> &registry,
               Devices &devices) {
    // LevelData also contains spawners, triggers and scripts. A candidate
    // entity must agree with the registry on ID, type, template and position.
    if (bytes.empty() || bytes.front() != 43)
        return;
    constexpr std::array<std::uint8_t, 6> entity{32, 0, 0, 0, 0, 0};
    for (size_t i = 4; i + 56 <= bytes.size(); ++i) {
        if (bytes[i] != 32 || std::memcmp(bytes.data() + i, entity.data(), entity.size()))
            continue;
        Cursor r(bytes.subspan(i + 6));
        auto id = r.get<Id>();
        auto it = registry.find(id);
        if (it == registry.end() || r.get<std::uint8_t>() != 0)
            continue;
        auto &mark = *it->second;
        auto pos = point(r);
        if (!valid(pos) || distance(pos, point(mark.at("position"))) > .05f)
            continue;
        try {
            auto name = names.lookup(Cursor(bytes.subspan(i - 4)).get<unsigned>());
            if (name != mark.at("template_id").get_ref<const std::string &>())
                continue;
            Device d{name, mark.at("kind"), point(mark.at("position"))};
            d.rotation = point(r);
            d.scale = point(r);
            r.skip(1); // component flag
            auto groups = checked_size(r.get<unsigned>(), 128);
            for (size_t g = 0; g < groups; ++g) {
                r.skip(4);
                properties(r, names, d);
            }
            // Some templates put the movement fields in the progress block,
            // others in the components above. Ignore unsupported conditions.
            if ((d.kind == "lift" || d.kind == "rope" || d.kind == "jump") && d.path.empty()) {
                // The condition identifier varies between areas. Match the
                // enclosing record layout and read just its first property set.
                constexpr Id none = std::numeric_limits<Id>::max();
                if (r.get<Id>() != none || r.get<std::uint16_t>() || r.get<std::uint8_t>() ||
                    r.get<Id>() != none || r.get<unsigned>() != 0)
                    continue;
                r.skip(4);
                if (r.get<std::uint16_t>() || r.get<unsigned>() != 3)
                    continue;
                r.skip(4); // condition name
                properties(r, names, d);
            }
            if (d.kind == "platform")
                d.path = platform_path(bytes, d);
            devices.emplace(id, std::move(d));
        } catch (const std::runtime_error &) {
            // Unknown or truncated optional components must not remove the marker.
        } catch (const std::out_of_range &) {
            // Missing string page.
        }
    }
}
void connect(Scene &scene, const Devices &devices) {
    std::map<Id, size_t> lifts;
    for (auto &[id, d] : devices) {
        if (d.kind == "jump" && d.path.size() == 1 && distance(d.position, d.path[0]) > .1f)
            scene.connections.push_back({"jump", id, 0, {d.position, d.path[0]}});
        if (d.kind == "platform" && d.path.size() >= 2)
            scene.connections.push_back({"platform", id, 0, d.path});
        if (d.kind == "lift" && d.path.size() >= 2) {
            lifts[id] = scene.connections.size();
            scene.connections.push_back({"lift", id, 0, d.path});
        }
    }
    for (auto &[id, d] : devices) {
        for (auto target : d.targets) {
            auto it = devices.find(target);
            if (it == devices.end() || target == id)
                continue;
            auto &other = it->second;
            if (d.kind == "rope" && other.kind == "rope" && d.position.y > other.position.y &&
                d.path.size() == 1 && other.path.size() == 1 && other.targets.size() == 1 &&
                other.targets.front() == id && d.targets.size() == 1) {
                scene.connections.push_back({"rope", id, target, {d.path.front(), other.path.front()}});
            } else if (d.kind == "switch" && other.kind == "door") {
                scene.connections.push_back({"control", id, target, {d.position, other.position}});
            } else if (d.name.starts_with("int_lifter_button") && lifts.contains(target)) {
                auto &lift = scene.connections[lifts.at(target)];
                auto stop = d.stop;
                if (!stop) {
                    // Only a unique same-height stop on this explicitly linked
                    // lift may fill an omitted target_state.
                    for (size_t n = 0; n < lift.points.size(); ++n)
                        if (std::abs(d.position.y - lift.points[n].y) < 1.f) {
                            if (stop) {
                                stop.reset();
                                break;
                            }
                            stop = n;
                        }
                }
                if (stop && *stop < lift.points.size())
                    lift.buttons.push_back({id, d.position, *stop, !d.stop});
            }
        }
    }
}
} // namespace
void load_connections(Scene &scene, const std::map<std::string, FileEntry> &files, const Cancel &cancel,
                      const AssetResolver &resolve) {
    std::unordered_map<Id, const Json *> registry;
    for (auto &m : scene.mechanisms) {
        if (!m.contains("entity_id") || !m["entity_id"].is_string())
            continue;
        auto kind = m.at("kind").get<std::string>();
        if (kind != "rope" && kind != "jump" && kind != "switch" && kind != "lift" && kind != "door" &&
            kind != "platform" && kind != "bridge")
            continue;
        auto &text = m["entity_id"].get_ref<const std::string &>();
        Id id{};
        auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), id);
        if (error == std::errc{} && end == text.data() + text.size() && id)
            registry.emplace(id, &m);
    }
    if (registry.empty())
        return;
    auto prefix = "Data/Json/LevelData/" + scene.id + "/";
    Names names{files, {}};
    Devices devices;
    for (auto it = files.lower_bound(prefix); it != files.end() && it->first.starts_with(prefix); ++it) {
        cancellation(cancel);
        try {
            partition(it->second.read(), names, registry, devices);
        } catch (const std::exception &e) {
            scene.warnings.push_back(std::string("Optional device paths unavailable: ") + e.what());
        }
    }
    connect(scene, devices);
    if (resolve && std::any_of(devices.begin(), devices.end(),
                               [](const auto &p) { return p.second.kind == "bridge"; })) {
        try {
            BridgeModels models(names, files);
            for (const auto &[id, d] : devices) {
                if (d.kind != "bridge")
                    continue;
                cancellation(cancel);
                try {
                    auto geometry = bridge_navigation(resolve(models.model(d.name)), resolve, d.position,
                                                      d.rotation, d.scale);
                    require(!geometry.faces.empty(), "Empty dynamic bridge navigation");
                    Connection link{"bridge", id};
                    link.deck = std::move(geometry.faces);
                    link.snap_extent = geometry.snap_extent;
                    // Display anchors only. Navigation uses the full authored
                    // deck and its own shore matching, never this diagonal.
                    Point a = link.deck[0].points[0], b = a;
                    for (int pass = 0; pass < 2; ++pass) {
                        float farthest = 0;
                        for (const auto &face : link.deck)
                            for (unsigned k = 0; k < face.count; ++k)
                                if (auto gap = distance(a, face.points[k]); gap > farthest) {
                                    farthest = gap;
                                    b = face.points[k];
                                }
                        if (!pass)
                            a = b;
                    }
                    link.points = {a, b};
                    scene.connections.push_back(std::move(link));
                } catch (const std::exception &e) {
                    scene.warnings.push_back("Bridge " + std::to_string(id) + " omitted: " + e.what());
                }
            }
        } catch (const std::exception &e) {
            scene.warnings.push_back(std::string("Bridge templates unavailable: ") + e.what());
        }
    }
}
void to_json(Json &j, const Connection &link) {
    j = {{"kind", link.kind},
         {"source", link.source},
         {"target", link.target},
         {"points", Json::array()},
         {"buttons", Json::array()}};
    for (auto p : link.points)
        j["points"].push_back(coordinates(p));
    for (auto &b : link.buttons)
        j["buttons"].push_back({{"id", b.id},
                                {"position", coordinates(b.position)},
                                {"stop", b.stop},
                                {"inferred", b.inferred}});
    if (link.kind == "bridge") {
        j["snap_extent"] = coordinates(link.snap_extent);
        j["deck"] = Json::array();
        for (const auto &face : link.deck) {
            Json points = Json::array();
            for (unsigned i = 0; i < face.count; ++i)
                points.push_back(coordinates(face.points[i]));
            j["deck"].push_back({{"points", points}, {"neighbours", face.neighbours}, {"area", face.area}});
        }
    }
}
void from_json(const Json &j, Connection &link) {
    Connection result{j.at("kind"), j.at("source"), j.at("target")};
    auto &points = j.at("points");
    require(points.is_array() && points.size() >= 2 && points.size() <= 256, "Invalid device path");
    for (auto &p : points)
        result.points.push_back(point(p));
    for (auto &b : j.at("buttons")) {
        auto index = b.at("stop").get<size_t>();
        require(index < result.points.size(), "Invalid lift button index");
        result.buttons.push_back({b.at("id"), point(b.at("position")), index, b.at("inferred")});
    }
    if (result.kind == "bridge") {
        result.snap_extent = point(j.at("snap_extent"));
        require(result.snap_extent.x > 0 && result.snap_extent.x <= 4 && result.snap_extent.y > 0 &&
                    result.snap_extent.y <= 4 && result.snap_extent.z > 0 && result.snap_extent.z <= 4,
                "Invalid bridge snapping extent");
        const auto &deck = j.at("deck");
        require(deck.is_array() && !deck.empty() && deck.size() <= 4096, "Invalid bridge navigation");
        for (const auto &entry : deck) {
            NavigationFace face;
            const auto &vertices = entry.at("points");
            require(vertices.is_array() && vertices.size() >= 3 && vertices.size() <= 6,
                    "Invalid bridge polygon");
            face.count = unsigned(vertices.size());
            for (unsigned i = 0; i < face.count; ++i)
                face.points[i] = point(vertices[i]);
            face.area = entry.at("area");
            require(face.area < 32, "Invalid bridge area");
            face.neighbours = entry.at("neighbours").get<std::array<std::int32_t, 6>>();
            for (auto index : face.neighbours)
                require(index >= -9 && index < int(deck.size()), "Invalid bridge adjacency");
            result.deck.push_back(face);
        }
    }
    link = std::move(result);
}
} // namespace endfield_map::assets
