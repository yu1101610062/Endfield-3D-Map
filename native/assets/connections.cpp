#include "connections.hpp"
#include "bridges.hpp"
#include "collision.hpp"
#include "effects.hpp"
#include "effect_states.hpp"
#include "interactive_capabilities.hpp"
#include "manual_transports.hpp"
#include "supports.hpp"
#include "mechanisms/authoring.hpp"
#include <charconv>
#include <cmath>
#include <memory>
#include <unordered_map>

namespace endfield_map::assets {
namespace {
struct InteractiveVariant {
    std::optional<unsigned> model;
    mechanisms::authoring::Properties properties;
};
InteractiveVariant interactive_variant(Cursor &r, const mechanisms::authoring::Lookup &lookup) {
    namespace a = mechanisms::authoring;
    require(r.get<std::uint8_t>() == 14, "Unknown interactive variant schema");
    InteractiveVariant out;
    auto boolean = [&] { auto value=r.get<std::uint8_t>(); require(value<=1,"Invalid optional presence"); return value!=0; };
    auto raw_optional = [&](size_t size) { boolean(); r.skip(size-1); };
    auto list = [&] {
        require(r.get<std::uint8_t>() == 2,"Unknown optional list"); boolean();
        auto n=r.get<std::int32_t>(); require(n>=-1 && n<=256,"Invalid optional list length"); return std::max(0,n);
    };
    auto append = [&](unsigned component) {
        auto properties = a::read_properties(r,lookup,"interactive-template-variant",component,"variant");
        out.properties.insert(out.properties.end(),properties.begin(),properties.end());
    };
    // Optional<T> is unmanaged for primitive T (including its alignment).
    // Reference-valued optionals use the two-member MemoryPack object layout.
    raw_optional(8); // aoiRadiusType
    r.skip(size_t(list())*4); // bornTag
    auto groups = r.get<std::uint8_t>();
    require(groups==0 || groups==1,"Unknown component override map");
    if (groups) {
        auto count=checked_size(r.get<unsigned>(),256);
        for(size_t i=0;i<count;++i) {
            auto component=r.get<unsigned>();
            require(r.get<std::uint8_t>()==1,"Unknown component property override");
            append(component);
        }
    }
    raw_optional(8); // delayRecyclePerformTime
    raw_optional(8); // delayToRecycleTime
    append(0); // diffProperties
    raw_optional(8); // facOccDis
    raw_optional(8); // factionIndex
    append(0); // globalVarDiff
    raw_optional(2); // hideInDialog
    append(0); // mapVarDiff
    require(r.get<std::uint8_t>()==2,"Unknown optional model");
    bool has_model=boolean(); auto model=r.get<unsigned>();
    if(has_model) { require(model && model!=UINT32_MAX,"Invalid optional model"); out.model=model; }
    // Mount-point dictionaries have a different element contract. Only the
    // empty form is currently supported; never guess through unknown bytes.
    require(list()==0,"Nonempty variant mount points unsupported");
    require(r.get<std::uint8_t>()==2,"Unknown optional guide variable"); boolean(); r.skip(4);
    return out;
}
InteractiveVariant selected_variant(View bytes,unsigned id,const mechanisms::authoring::Lookup &lookup) {
    std::optional<InteractiveVariant> result;
    for(size_t i=13;i+5<bytes.size();++i) {
        Cursor r(bytes.subspan(i));
        if(r.get<unsigned>()!=id || r.data[r.pos]!=14) continue;
        std::optional<InteractiveVariant> candidate;
        try { candidate=interactive_variant(r,lookup); } catch(const std::exception &) { continue; }
        require(!result,"Ambiguous interactive variant"); result=std::move(candidate);
    }
    require(result.has_value(),"Interactive variant layout unsupported");
    return std::move(*result);
}

}
unsigned interactive_model_reference(View bytes, unsigned root, unsigned id) {
    Cursor r(bytes);
    require(r.get<std::uint8_t>() == 26 && r.get<unsigned>() == root, "Unsupported interactive model layout");
    r.skip(4);
    require(r.get<unsigned>() == root, "Interactive base template mismatch");
    r.seek(13);
    auto hashes = checked_size(r.get<unsigned>(), 4096);
    r.seek(32 + 4 * hashes);
    unsigned model=r.get<unsigned>();
    if(id!=root) {
        auto variant=selected_variant(bytes,id,[](unsigned token){return std::to_string(token);});
        if(variant.model) model=*variant.model;
    }
    require(model && model!=UINT32_MAX, "Interactive model not resolved");
    return model;
}

PlatformSpline platform_spline(View bytes, unsigned id) {
    std::optional<PlatformSpline> result;
    for (size_t offset = 0; offset + 42 <= bytes.size(); ++offset) {
        if (bytes[offset] != 7 || bytes[offset + 1] > 1) continue;
        std::optional<PlatformSpline> candidate;
        try {
            Cursor r(bytes.subspan(offset));
            r.skip(1);
            PlatformSpline s; s.closed = r.get<std::uint8_t>() != 0;
            auto list_count = [&] {
                auto n = r.get<std::int32_t>();
                require(n >= -1 && n <= 64, "Invalid spline list");
                return n < 0 ? 0u : unsigned(n);
            };
            std::vector<int> keys;
            for (unsigned n = list_count(); n; --n) keys.push_back(r.get<int>());
            for (unsigned n = list_count(); n; --n) {
                float progress = r.get<float>();
                require(std::isfinite(progress) && progress >= 0 && progress <= 1,
                        "Invalid spline progress");
            }
            auto count = list_count();
            require(count >= 2, "Missing platform knots");
            std::vector<Point> local;
            auto v3 = [&] { return Point{r.get<float>(), r.get<float>(), r.get<float>()}; };
            auto finite = [](Point p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); };
            for (unsigned i = 0; i < count; ++i) {
                auto p = v3(), in = v3(), out = v3();
                require(finite(p) && finite(in) && finite(out) &&
                            std::hypot(p.x,p.y,p.z) < 2000 &&
                            std::hypot(in.x,in.y,in.z) < .00001f &&
                            std::hypot(out.x,out.y,out.z) < .00001f,
                        "Curved platform spline unsupported");
                float norm = 0;
                for (int q = 0; q < 4; ++q) { float x = r.get<float>(); require(std::isfinite(x), "Invalid knot rotation"); norm += x*x; }
                require(std::abs(norm-1) < .001f, "Invalid knot rotation");
                float width = r.get<float>();
                require(std::isfinite(width) && width > 0, "Invalid spline width");
                local.push_back(p);
            }
            s.anchor = v3(); s.rotation = v3(); s.id = r.get<unsigned>();
            require(s.id == id && finite(s.anchor) && finite(s.rotation), "Different spline record");
            for (int key : keys) require(key >= 0 && unsigned(key) < count, "Invalid spline key index");
            // Unity Quaternion.Euler uses Z, X, Y rotations in that order.
            constexpr double rad = 3.14159265358979323846 / 180.;
            auto cx=std::cos(s.rotation.x*rad), sx=std::sin(s.rotation.x*rad);
            auto cy=std::cos(s.rotation.y*rad), sy=std::sin(s.rotation.y*rad);
            auto cz=std::cos(s.rotation.z*rad), sz=std::sin(s.rotation.z*rad);
            for (auto p : local) {
                double x=cz*p.x-sz*p.y, y=sz*p.x+cz*p.y, z=p.z;
                double yy=cx*y-sx*z, zz=sx*y+cx*z;
                s.points.push_back({float(cy*x+sy*zz+s.anchor.x),float(yy+s.anchor.y),float(-sy*x+cy*zz+s.anchor.z)});
            }
            candidate = std::move(s);
        } catch (const std::exception &) { continue; }
        require(!result, "Ambiguous partition spline identity");
        result = std::move(candidate);
    }
    require(result.has_value(), "Missing or unsupported partition spline");
    return std::move(*result);
}

bool supported_platform_mesh_flags(unsigned flags) {
    // ColliderOptions.NeedStepEvent requests a step notification; native
    // IsWalkableCollider tests Unwalkable (0x8), not this event bit (0x80).
    // These are gameplay options, not the unrelated camera-query mask.
    constexpr unsigned movable_base=1u, need_step_event=0x80u, ignore_follow=0x40000u;
    return (flags & movable_base)!=0 && (flags & ~(movable_base|need_step_event|ignore_follow))==0;
}
namespace {
void platform_pose_geometry(Connection &link, std::vector<Point> collision,
                            const std::vector<Point> &standing_collision) {
    require(link.points.size()>=2 && link.points.size()<=64 && !collision.empty() &&
                collision.size()%3==0 && collision.size()<=300000,"Invalid platform pose/body geometry");
    require(!standing_collision.empty() && standing_collision.size()%3==0 &&
                standing_collision.size()<=collision.size(),"Missing physical platform standing geometry");
    auto support=support_faces(standing_collision);
    require(!support.empty() && support.size()<=4096 && support.size()*link.points.size()<=65536,
            "Missing or excessive physical platform top surface");
    link.platform_collision=std::move(collision);
    link.platform_decks.clear();
    const auto first=link.points.front();
    for(auto pose:link.points) {
        auto deck=support;
        for(auto &face:deck)for(unsigned i=0;i<face.count;++i) {
            auto &p=face.points[i];p={p.x+pose.x-first.x,p.y+pose.y-first.y,p.z+pose.z-first.z};
        }
        link.platform_decks.push_back(std::move(deck));
    }
}
}
Connection manual_platform_poses(std::uint64_t source, const std::vector<Point> &knots,
                                 int first_state, int last_state, std::vector<Point> collision,
                                 const std::vector<Point> &standing_collision) {
    require(source && knots.size()>=2 && knots.size()<=64 && first_state>=0 &&
                last_state>first_state && size_t(last_state)<knots.size(),"Invalid manual platform state/knot range");
    Connection link{"platform",source};
    link.platform_motion="callable_waypoints";
    for(int state=first_state;state<=last_state;++state) {
        auto p=knots[size_t(state)];
        require(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z),"Invalid manual platform pose");
        if(!link.points.empty()) {
            auto previous=link.points.back();
            require(std::hypot(p.x-previous.x,p.y-previous.y,p.z-previous.z)>.01f,
                    "Coincident manual platform states");
        }
        link.points.push_back(p);link.platform_state_indices.push_back(state);
    }
    platform_pose_geometry(link,std::move(collision),standing_collision);
    return link;
}

namespace {
namespace authored = mechanisms::authoring;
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
    authored::Properties properties;
    std::vector<std::string> issues;
    bool parsed = false;
    bool ambiguous = false;
    bool spline_closed = false;
    std::string partition_file;
    InteractiveCapabilities capabilities;
    authored::Properties resolved_properties;
    std::map<std::string,std::vector<Point>> paths;
    struct Action {Id target;std::optional<size_t> stop;unsigned component;bool lift_call_only=false;};
    std::vector<Action> actions;
    Json instance_state=Json::object();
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
    const Json &model_table;
    std::map<unsigned,Json> state_graphs;
    BridgeModels(Names &n, const std::map<std::string, FileEntry> &f, const Json &models)
        : names(n), files(f), model_table(models) {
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
    InteractiveCapabilities inspect(const std::string &name,const authored::Properties &instance,unsigned version) {
        auto id=ids.at(name),root=roots.at(id);
        auto [it,fresh]=data.try_emplace(root);
        if(fresh)it->second=files.at(paths.at(root)).read();
        return interactive_capabilities(it->second,root,id,[&](unsigned token){return names.lookup(token);},
                                        instance,paths.at(root),version);
    }
    const Json &state_graph(unsigned model) {
        auto it=state_graphs.find(model);if(it!=state_graphs.end())return it->second;
        auto path="Data/Json/Interactive/ModelViewStateControllerData/"+names.lookup(model)+".json";
        auto graph=parse_effect_states(files.at(path).read(),[&](unsigned token){return names.lookup(token);});
        require(graph.at("modelId")==names.lookup(model),"Model state graph identity mismatch");
        return state_graphs.emplace(model,std::move(graph)).first->second;
    }
    std::tuple<std::string, float, Json> model(unsigned model, bool need_envelope) {
        require(model && model!=UINT32_MAX,"Model component reference missing");
        auto result = names.lookup(model);
        require(!result.empty() && result.find_first_not_of(
                        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == result.npos,
                "Unsupported dynamic bridge model");
        if (model_table.empty()) // resource-independent legacy fixtures
            return {"assets/beyond/dynamicassets/gameplay/interactives/postmodels/" + result + ".prefab", 1.f,
                    Json()};
        const auto &row = model_table.at("data").at(result);
        auto path = row.at("path").get<std::string>();
        std::replace(path.begin(), path.end(), '\\', '/');
        std::transform(path.begin(), path.end(), path.begin(),
                       [](unsigned char c) { return char(std::tolower(c)); });
        float scale = row.at("scaleFactor");
        require(row.value("type", -1) == 0 && std::isfinite(scale) && scale > 0 && scale <= 100 &&
                    path.starts_with("assets/beyond/dynamicassets/gameplay/interactives/postmodels/") &&
                    path.ends_with(".prefab") && path.find("..") == path.npos,
                "Unsupported interactive model mapping");
        Json envelope;
        if (!need_envelope)
            return {path, scale, envelope};
        const auto &extra = model_table.at("extraData_interactive");
        if (extra.contains(result) && extra.at(result).value("shape", -1) == 1)
            envelope = extra.at(result);
        // Scaled aliases can carry a placeholder shape. Only reuse a unique
        // authored box belonging to this exact prefab, with base scale one.
        if (envelope.is_null())
            for (const auto &[key, candidate] : model_table.at("data").items()) {
                if (candidate.value("path", "") != row.at("path").get<std::string>() ||
                    candidate.value("scaleFactor", 0.f) != 1.f || !extra.contains(key) ||
                    extra.at(key).value("shape", -1) != 1)
                    continue;
                if (!envelope.is_null() && envelope != extra.at(key))
                    throw std::runtime_error("Ambiguous door model envelope");
                envelope = extra.at(key);
            }
        return {path, scale, envelope};
    }
};
void properties(Cursor &r, Names &names, Device &d, const std::string &file, unsigned component,
                const std::string &layer = "instance-component") {
    auto props = authored::read_properties(r, [&](unsigned n) { return names.lookup(n); }, file, component, layer);
    d.properties.insert(d.properties.end(), std::make_move_iterator(props.begin()),
                         std::make_move_iterator(props.end()));
}
void movement(Device &d) {
    d.resolved_properties.clear();d.targets.clear();d.paths.clear();d.actions.clear();
    std::set<Id> targets;
    std::set<std::string> conflicting_families;
    for(const auto &component:d.capabilities.components) {
        auto semantic=mechanisms::component_semantic(component.component);
        d.resolved_properties.insert(d.resolved_properties.end(),component.properties.begin(),component.properties.end());
        auto path_key=semantic=="interaction_launch"?"target_position":semantic=="floor_mask"?"position_list":
                      semantic=="binary_presence" && component.component=="Beyond.Gameplay.Core.InteractiveVerticalRopeComponent"?"rope_end_pos":"";
        std::string family=semantic=="interaction_launch"?"jump":semantic=="floor_mask"?"lift":*path_key?"rope":"";
        if(*path_key) {
            const bool entity_launch=family=="jump" && component.component=="Beyond.Gameplay.Core.JumpMachineComponent";
            const auto &scope=(family=="rope" || family=="lift" || entity_launch)?d.capabilities.entity_properties:component.properties;
            // VerticalRope resolves an EntityPtr target; rope_end_pos is a
            // visual attachment parameter, not the transport's destination.
            std::string launch_unknown;
            auto points=family=="rope"?std::vector<Point>{d.position}:family=="jump"?
                launch_destinations(d.capabilities,component,launch_unknown):authored::points(scope,path_key);
            if(!launch_unknown.empty())d.issues.push_back(launch_unknown);
            bool safe=!points.empty();for(auto p:points)safe &= distance(p,d.position)<2000;
            auto authored_path=authored::unique(scope,path_key);
            if(family!="rope" && authored_path && authored_path->layer=="template") {
                bool placeholder=true;for(auto p:points)placeholder &= distance(p,{})<.00001f;
                if(placeholder)safe=false;
            }
            if(conflicting_families.contains(family))continue;
            if(safe && !d.paths.contains(family))d.paths[family]=std::move(points);
            else if(safe){d.paths.erase(family);conflicting_families.insert(family);d.issues.push_back("conflicting-component-paths:"+family);}
        }
        if(family=="rope")for(auto target:authored::targets(d.capabilities.entity_properties))targets.insert(target);
        if(semantic=="target_state_action") {
            std::optional<size_t> stop;
            if(auto value=authored::integer(component.properties,"target_state");value && *value<=255)stop=size_t(*value);
            for(auto target:authored::targets(component.properties))d.actions.push_back({target,stop,component.component_index.value_or(UINT32_MAX)});
        }
        if(semantic=="lift_call_access") {
            std::string unknown;
            if(auto call=lift_call_binding(component,unknown))
                d.actions.push_back({call->target,call->floor,component.component_index.value_or(UINT32_MAX),true});
            if(!unknown.empty())d.issues.push_back(unknown);
        }
    }
    d.targets.assign(targets.begin(),targets.end());
    if(auto component=component_with_semantic(d.capabilities,"curve_configuration"))
        if(auto spline=authored::integer(component->properties,"spline_id");spline && *spline<=UINT32_MAX)
            d.spline=unsigned(*spline);
}

using Devices = std::map<Id, Device>;
Device instance_device(const Json &full,const Json &mark,const std::string &file) {
    Device d{mark.at("template_id"),mark.at("kind"),point(mark.at("position"))};
    require(full.at("entityType")==32 && full.at("entityDataIdKey").at("text")==d.name,
            "Interactive instance template mismatch");
    auto vector=[](const Json &v){return Point{v.at("x"),v.at("y"),v.at("z")};};
    require(distance(vector(full.at("position")),d.position)<.05f,"Interactive instance position mismatch");
    d.rotation=vector(full.at("rotation"));d.scale=vector(full.at("scale"));
    auto append=[&](const Json &rows,unsigned component,const char *layer) {
        for(const auto &j:rows) {
            authored::Property p;p.key=j.at("key");p.type=j.at("type");p.component=component;p.layer=layer;p.source=file;
            if(j.contains("key_index"))p.key_index=j.at("key_index").get<unsigned>();
            for(const auto &v:j.at("values")) {
                authored::Atom a{v.at("bits").get<Id>(),v.at("string_index").get<unsigned>()};
                if(v.contains("text") && v.at("text").is_string())a.text=v.at("text").get<std::string>();
                p.values.push_back(std::move(a));
            }
            d.properties.push_back(std::move(p));
        }
    };
    for(const auto &group:full.at("componentProperties"))append(group.at(1),group.at(0).get<unsigned>(),"instance-component");
    append(full.at("properties"),UINT32_MAX,"instance-entity");
    for(auto key:{"globalProperties","mapProperties","progressLockCondition","isLocked","modelScale"})
        d.instance_state[key]=full.at(key);
    d.partition_file=file;d.parsed=true;return d;
}
void insert_instance(Devices &devices,Id key,Device d) {
    if (auto old=devices.find(key);old!=devices.end() && old->second.parsed) {
        old->second.issues.push_back("duplicate-instance-record");old->second.ambiguous=true;
        old->second.path.clear();old->second.targets.clear();
    } else devices.insert_or_assign(key,std::move(d));
}
void partition(View bytes, Names &names, const std::unordered_map<Id, const Json *> &registry,
               Devices &devices, const std::string &file, std::map<Id,std::vector<Json>> &briefs,
               const Cancel &cancel) {
    // LevelData also contains spawners, triggers and scripts. A candidate
    // entity must agree with the registry on ID, type, template and position.
    if (bytes.empty() || bytes.front() != 43)
        return;
    if(!briefs.empty())for(size_t offset=1;offset+21<=bytes.size();++offset) {
        if((offset&4095)==0)cancellation(cancel);
        if(bytes[offset]!=9)continue; // exact LevelScriptBriefData member count
        // StringPathHash occupies 8 bytes, followed by the risk-reference
        // list. Validate this cheap fixed prefix before the typed decoder;
        // scriptId itself is the LAST field and is never found by a guessed
        // negative offset. Known registry ownership cross-checks the result.
        Cursor prefix(bytes.subspan(offset+9));auto count=prefix.get<std::int32_t>();
        if(count < -1 || count>65536 || size_t(std::max(0,count))>(bytes.size()-offset-13)/8)continue;
        try {
            auto brief=read_interactive_script_brief_wire(bytes.subspan(offset),
                [&](unsigned token){return names.lookup(token);});
            auto id=brief.at("scriptId").get<Id>();auto found=briefs.find(id);
            if(found==briefs.end())continue;
            auto size=brief.at("_bytes").get<size_t>();
            require(size>=21 && size<=bytes.size()-offset &&
                        Cursor(bytes.subspan(offset+size-8)).get<Id>()==id,"Script brief identity/length mismatch");
            brief["_source"]=file;brief["_offset"]=offset;
            found->second.push_back(std::move(brief));
        }catch(const std::exception &) {continue;}
    }
    constexpr std::array<std::uint8_t, 4> entity{32, 0, 0, 0};
    for (size_t i = 4; i + 56 <= bytes.size(); ++i) {
        if (bytes[i] != 32 || std::memcmp(bytes.data() + i, entity.data(), entity.size()))
            continue;
        Cursor r(bytes.subspan(i + 6));
        auto id = r.get<Id>();
        auto it = registry.find(id);
        if (it == registry.end() || r.get<std::uint8_t>() > 1)
            continue;
        auto &mark = *it->second;
        auto pos = point(r);
        if (!valid(pos) || distance(pos, point(mark.at("position"))) > .05f)
            continue;
        try {
            auto name = names.lookup(Cursor(bytes.subspan(i - 4)).get<unsigned>());
            if (name != mark.at("template_id").get_ref<const std::string &>())
                continue;
            // The entityType marker lies 29 bytes after the v29 serialized
            // LevelInteractiveData header. Decode the entire registered object,
            // including its condition union, rather than treating a quest key
            // as a component ID or guessing the tail's byte length.
            require(i>=29,"Missing interactive object header");
            auto full=read_interactive_instance_wire(bytes.subspan(i-29),[&](unsigned token){return names.lookup(token);});
            require(full.at("levelLogicId").get<Id>()==id && full.at("entityType")==32 &&
                    full.at("entityDataIdKey").at("text")==name,"Interactive instance identity mismatch");
            insert_instance(devices,id,instance_device(full,mark,file));
        } catch (const std::runtime_error &e) {
            // Unknown or truncated optional components must not remove the marker.
            devices.at(id).issues.push_back(std::string("instance-read-error: ") + e.what());
        } catch (const std::out_of_range &e) {
            // Missing string page.
            devices.at(id).issues.push_back(std::string("instance-read-error: ") + e.what());
        }
    }
}
Json script_instances(const std::map<std::string,FileEntry> &files,Names &names,
    const std::unordered_map<Id,const Json *> &registry,Devices &devices,unsigned resource_version,const Cancel &cancel) {
    std::map<Id,std::map<unsigned,Id>> wanted;
    for(const auto &[key,mark]:registry)if(mark->contains("script_id") && mark->contains("slot_id"))
        wanted[mark->at("script_id").get<Id>()].emplace(mark->at("slot_id").get<unsigned>(),key);
    std::map<Id,std::vector<std::string>> sources;
    constexpr std::string_view prefix="Data/Json/LevelScriptData/";
    for(auto it=files.lower_bound(std::string(prefix));it!=files.end() && it->first.starts_with(prefix);++it) {
        auto stem=std::filesystem::path(it->first).stem().string();Id id=0;
        auto [end,error]=std::from_chars(stem.data(),stem.data()+stem.size(),id);
        if(error==std::errc{} && end==stem.data()+stem.size() && wanted.contains(id))sources[id].push_back(it->first);
    }
    Json scripts=Json::array();
    for(const auto &[id,slots]:wanted) {
        cancellation(cancel);
        Json summary={{"script_id",id},{"complete",false}};
        try {
            require(resource_version==interactive_schema_resource_version(),"script-schema-resource-version-mismatch");
            require(sources[id].size()==1,"Missing or ambiguous script resource identity");
            const auto &file=sources[id].front();summary["source"]=file;
            auto full=read_interactive_script_wire(files.at(file).read(),[&](unsigned token){return names.lookup(token);});
            require(full.at("scriptId").get<Id>()==id,"Script resource identity mismatch");
            // Preserve the operation/region graph once per script; do not copy
            // it into every slot or use it as an unconditional state command.
            for(auto field:{"actionMap","activeShapeList","startShapeList","startType","endType",
                "triggerVolumes","properties","propertyIdToKeyMap","parentLevelScriptId","lstTemplatePath",
                "modules","taskMap","resetModeWhenActive","resetModeWhenEnd","interactiveLocks",
                "refWorldEntityIdList","interactiveActiveRiskEntityIdList"})
                summary[field]=full.at(field);
            std::set<unsigned> found;
            for(const auto &pair:full.at("interactives")) {
                const auto slot=pair.at(0).get<unsigned>();const auto &instance=pair.at(1);
                require(found.insert(slot).second,"Duplicate script slot identity");
                auto selected=slots.find(slot);if(selected==slots.end())continue;
                const auto key=selected->second;const auto &mark=*registry.at(key);
                try {
                    require(instance.at("belongLevelScriptId").get<Id>()==id &&
                            authored::script_key(id,slot)==key,"Script slot owner mismatch");
                    auto d=instance_device(instance,mark,file);
                    d.instance_state["script_source"]={{"script_id",id},{"slot_id",slot},{"source",file}};
                    insert_instance(devices,key,std::move(d));
                }catch(const std::exception &e){devices.at(key).issues.push_back(std::string("script-slot-read-error: ")+e.what());}
            }
            for(const auto &[slot,key]:slots)if(!found.contains(slot))devices.at(key).issues.push_back("registered-script-slot-missing");
            summary["complete"]=true;
        }catch(const std::exception &e) {
            summary["unknown"]=e.what();
            for(const auto &[slot,key]:slots)devices.at(key).issues.push_back(std::string("script-read-error: ")+e.what());
        }
        scripts.push_back(std::move(summary));
    }
    return scripts;
}
struct PlatformBody {
    std::vector<Point> collision;
    std::vector<Point> standing_collision;
    Json evidence = Json::array();
};
PlatformBody platform_body(const BundleFiles &prefab, const std::string &path,
                          const AssetDependencyResolver &dependency, Point origin, Point rotation,
                          Point scale, const Cancel &cancel) {
    using LocalId=std::int64_t;
    PlatformBody output;
    const auto expected_root=std::filesystem::path(path).stem().string();
    auto ref=[](const Json &j) {
        require(j.at("m_FileID").get<int>()==0,"Nonlocal platform hierarchy");
        return j.at("m_PathID").get<LocalId>();
    };
    auto enabled=[](const Json &j) {return j.is_boolean()?j.get<bool>():j.get<int>()!=0;};
    std::map<std::pair<std::string,LocalId>,std::vector<Point>> decoded;
    for(const auto &[filename,bytes]:prefab) {
        cancellation(cancel);
        if(filename.ends_with(".resS") || filename.ends_with(".resource")) continue;
        SerializedFile file(bytes);
        std::map<LocalId,Json> objects,transforms;
        std::map<LocalId,LocalId> by_object;
        std::vector<std::pair<int,Json>> colliders;
        for(const auto &o:file.objects) {
            int type=file.class_id(o);
            if(type==1) objects.emplace(o.id,file.read(o));
            else if(type==4) {
                auto tr=file.read(o); require(by_object.emplace(ref(tr.at("m_GameObject")),o.id).second,"Duplicate platform transform");
                transforms.emplace(o.id,std::move(tr));
            } else if(type==135183052 || type==64 || type==65 || type==135 || type==136 || type==143 || type==154)
                colliders.push_back({type,file.read(o)});
        }
        for(const auto &[type,c]:colliders) {
            Json chain=Json::array();
            std::set<LocalId> visited;
            bool active=true; std::string root_name;
            for(auto t=by_object.at(ref(c.at("m_GameObject")));t;) {
                require(visited.size()<128 && visited.insert(t).second,"Cyclic platform hierarchy");
                const auto &tr=transforms.at(t), &go=objects.at(ref(tr.at("m_GameObject")));
                active &= enabled(go.at("m_IsActive"));
                auto parent=ref(tr.at("m_Father"));
                if(parent)
                    chain.push_back({{"position",tr.at("m_LocalPosition")},{"rotation",tr.at("m_LocalRotation")},{"scale",tr.at("m_LocalScale")}});
                else root_name=go.at("m_Name").get<std::string>();
                t=parent;
            }
            // ModelViewPart replaces the prefab root TRS with its configured
            // local transform; child transforms remain authored. Applying the
            // prefab scale as well would scale variants a second time.
            if(root_name!=expected_root || !active || !enabled(c.at("m_Enabled")) || enabled(c.at("m_IsTrigger"))) continue;
            require(type==135183052,"Unsupported collider in moving platform body");
            require(c.at("m_ColliderOptions").get<unsigned>()==0 && ref(c.at("m_ComplexMesh"))==0,
                    "Unknown moving-platform collider modifiers");
            for(auto key:{"m_ConvexMeshColliders","m_BoxColliders","m_CapsuleColliders","m_SphereColliders"})
                require(c.at(key).is_array() && c.at(key).empty(),"Unsupported moving-platform primitive shape");
            const auto &meshes=c.at("m_MeshColliders");
            require(meshes.is_array() && meshes.size()<=128,"Invalid moving-platform mesh count");
            for(const auto &shape:meshes) {
                if(enabled(shape.at("isTrigger"))) continue;
                auto gameplay_flags=shape.at("gameplayOption").get<unsigned>();
                const bool standing=supported_platform_mesh_flags(gameplay_flags);
                // A platform can also contain ordinary solid meshes (flags=0).
                // Keep them for full-body clearance, but only MovableBase
                // shapes supply boarding decks; a decoration is not a carrier.
                require(standing || gameplay_flags==0,"Unsupported platform mesh gameplay flags");
                auto file_id=shape.at("mesh").at("m_FileID").get<int>();
                auto mesh_id=shape.at("mesh").at("m_PathID").get<LocalId>();
                require(file_id>=0 && size_t(file_id)<=file.external_names.size() && mesh_id,
                        "Invalid platform mesh pointer");
                auto external=file_id?file.external_names[file_id-1]:filename;
                auto cache_key=std::pair{external,mesh_id};
                auto [cache,fresh]=decoded.try_emplace(cache_key);
                std::string mesh_name;
                if(fresh) {
                    require(!file_id || bool(dependency),"Platform dependency resolver missing");
                    auto resource=file_id?dependency(path,external):BundleFiles{{filename,bytes}};
                    bool found=false;
                    for(const auto &[cab,payload]:resource) {
                        if(cab.ends_with(".resS") || cab.ends_with(".resource"))continue;
                        SerializedFile source(payload);
                        for(const auto &o:source.objects) if(o.id==mesh_id) {
                            require(!found && source.class_id(o)==43,"Ambiguous external platform mesh identity");
                            Cursor raw(slice(payload,o.offset,o.size));mesh_name=raw.string32();
                            std::transform(mesh_name.begin(),mesh_name.end(),mesh_name.begin(),[](unsigned char c){return char(std::tolower(c));});
                            cache->second=collision_mesh(BundleFiles{{cab,payload}},mesh_name);found=true;
                        }
                    }
                    require(found && !cache->second.empty(),"External platform mesh not found");
                }
                auto shape_chain=chain;
                Json local_pose={{"position",shape.at("position")},{"rotation",shape.at("rotation")},{"scale",shape.at("scale")}};
                shape_chain.insert(shape_chain.begin(),local_pose);
                auto transformed=effect_transform_collision(cache->second,shape_chain,origin,rotation,scale);
                require(output.collision.size()+transformed.size()<=300000,"Moving platform body budget exceeded");
                output.collision.insert(output.collision.end(),transformed.begin(),transformed.end());
                if(standing)output.standing_collision.insert(output.standing_collision.end(),transformed.begin(),transformed.end());
                output.evidence.push_back({{"class_id",type},{"external",external},{"mesh_object",mesh_id},
                    {"mesh_name",mesh_name},{"triangle_count",transformed.size()/3},{"root_transform_replaced",true},
                    {"gameplay_flags",gameplay_flags},{"ignore_follow",bool(gameplay_flags&0x40000u)},
                    {"need_step_event",bool(gameplay_flags&0x80u)},{"standing_support",standing},
                    {"position",coordinates(origin)},{"rotation",coordinates(rotation)},{"scale",coordinates(scale)},
                    {"child_transform_chain",shape_chain}});
            }
        }
    }
    require(!output.collision.empty(),"No complete physical moving-platform body");
    require(!output.standing_collision.empty(),"No physical moving-platform carrier mesh");
    return output;
}
void connect(Scene &scene, Devices &devices) {
    std::map<Id,size_t> lifts;
    for(const auto &[id,d]:devices) {
        if(d.ambiguous || !d.parsed)continue;
        if(auto it=d.paths.find("jump");it!=d.paths.end() && it->second.size()==1 && distance(d.position,it->second.front())>.1f)
            scene.connections.push_back({"jump",id,0,{d.position,it->second.front()}});
        if(auto it=d.paths.find("lift");it!=d.paths.end() && it->second.size()>=2) {
            lifts[id]=scene.connections.size();scene.connections.push_back({"lift",id,0,it->second});
        }
    }
    for(auto &[id,d]:devices) {
        if(d.ambiguous || !d.parsed)continue;
        for(auto target:d.targets) {
            auto it=devices.find(target);if(it==devices.end() || it->second.ambiguous || target==id)continue;
            const auto &other=it->second;
            auto a=d.paths.find("rope");auto b=other.paths.find("rope");
            if(a!=d.paths.end() && b!=other.paths.end() && d.position.y>other.position.y &&
                    a->second.size()==1 && b->second.size()==1 && d.targets.size()==1 &&
                    other.targets.size()==1 && other.targets.front()==id)
                scene.connections.push_back({"rope",id,target,{a->second.front(),b->second.front()}});
        }
        for(const auto &action:d.actions) {
            auto it=devices.find(action.target);if(it==devices.end() || it->second.ambiguous || action.target==id)continue;
            const auto &other=it->second;
            if(!action.lift_call_only && (capability_behavior(other.capabilities,"gate") || capability_behavior(other.capabilities,"stateful_surface")))
                scene.connections.push_back({"control",id,action.target,{d.position,other.position}});
            else if(auto lift_it=lifts.find(action.target);lift_it!=lifts.end()) {
                auto &lift=scene.connections[lift_it->second];auto stop=action.stop;
                if(stop && *stop<lift.points.size())lift.buttons.push_back({id,d.position,*stop,false});
                else d.issues.push_back("unproved-stop-binding:"+std::to_string(action.target));
            }
        }
    }
}

} // namespace
void load_connections(Scene &scene, const std::map<std::string, FileEntry> &files, const Cancel &cancel,
                      const AssetResolver &resolve, const Json &model_table, const AssetDependencyResolver &dependency) {
    auto &inventory=scene.interactives.empty()?scene.mechanisms:scene.interactives;
    std::unordered_map<Id,const Json *> registry;
    for(const auto &mark:inventory)if(auto id=authored::marker_key(mark))registry.emplace(id,&mark);
    auto prefix = "Data/Json/LevelData/" + scene.id + "/";
    Names names{files, {}};
    Devices devices;
    std::map<Id,std::vector<Json>> briefs;
    // Keep all known nodes even if they lack a supported LevelData layout.
    // They can be reference recipients; they must not acquire invented paths.
    for (const auto &[id, mark] : registry) {
        devices.emplace(id, Device{mark->at("template_id"), mark->at("kind"), point(mark->at("position"))});
        if(mark->contains("script_id"))briefs.try_emplace(mark->at("script_id").get<Id>());
    }
    for (auto it = files.lower_bound(prefix); it != files.end() && it->first.starts_with(prefix); ++it) {
        cancellation(cancel);
        try {
            partition(it->second.read(), names, registry, devices, it->first,briefs,cancel);
        } catch (const std::exception &e) {
            scene.warnings.push_back(std::string("Optional device paths unavailable: ") + e.what());
        }
    }
    auto scripts=script_instances(files,names,registry,devices,scene.version,cancel);
    for(auto &script:scripts) {
        const auto &matches=briefs.at(script.at("script_id").get<Id>());
        script["brief_complete"]=matches.size()==1;
        if(matches.size()==1)script["brief"]=matches.front();
        else script["brief_unknown"]=matches.empty()?"registered-script-brief-not-found":"ambiguous-script-brief-identity";
    }
    std::unique_ptr<BridgeModels> models;
    try {models=std::make_unique<BridgeModels>(names,files,model_table);}
    catch(const std::exception &e){scene.warnings.push_back(std::string("Interactive capability catalog unavailable: ")+e.what());}
    std::map<std::string,Bytes> spline_sources;
    for(auto &[id,d]:devices) {
        cancellation(cancel);
        if(!models){d.issues.push_back("interactive-template-catalog-unavailable");continue;}
        try {
            d.capabilities=models->inspect(d.name,d.properties,scene.version);
            d.issues.insert(d.issues.end(),d.capabilities.unknowns.begin(),d.capabilities.unknowns.end());
            movement(d);
            if(d.spline && !d.partition_file.empty()) {
                auto [file,fresh]=spline_sources.try_emplace(d.partition_file);
                if(fresh)file->second=files.at(d.partition_file).read();
                auto spline=platform_spline(file->second,*d.spline);
                d.path=std::move(spline.points);d.spline_closed=spline.closed;
            }
        } catch(const std::exception &e){d.issues.push_back(std::string("capability-discovery: ")+e.what());}
    }
    connect(scene, devices);
    scene.mechanism_graph = {{"schema", 2}, {"nodes", Json::array()}, {"relations", Json::array()},
                             {"component_schema",interactive_schema_identity()},{"scripts",std::move(scripts)}};
    std::set<Id> keys;
    for (auto &mark : inventory) {
        auto key = authored::marker_key(mark);
        if (!key || !keys.insert(key).second) continue;
        mark["navigation_id"] = key;
        Json node = {{"id", key}, {"marker", mark.at("id")}, {"kind", mark.at("kind")},
                     {"position", mark.at("position")}, {"template_id", mark.value("template_id", "")},
                     {"properties", Json::array()}, {"issues", Json::array()}};
        auto it = devices.find(key);
        if (it != devices.end()) {
            const auto &d = it->second;
            mark["navigation_kind"] = d.kind;
            node["navigation_kind"] = d.kind;
            node["movement_hint"] = authored::movement_hint(d.kind, d.properties);
            node["parsed"] = d.parsed;
            node["properties"] = d.resolved_properties;
            node["instance_properties"] = d.properties;
            node["component_inventory"] = d.capabilities.inventory;
            node["capabilities"] = d.capabilities.capabilities;
            node["template_complete"] = d.capabilities.complete;
            node["global_properties"] = d.capabilities.global_properties;
            node["entity_properties"] = d.capabilities.entity_properties;
            node["instance_state"] = d.instance_state;
            node["rotation"] = coordinates(d.rotation);
            node["scale"] = coordinates(d.scale);
            node["conditions"] = authored::conditions(d.resolved_properties);
            for(auto field:{"entity_id","script_id","slot_id"})if(mark.contains(field))node[field]=mark.at(field);
            node["issues"] = d.issues;
            for(const auto &component:d.capabilities.components) {
            const auto &relation_scope=component.component=="Beyond.Gameplay.Core.InteractiveVerticalRopeComponent"?
                d.capabilities.entity_properties:component.properties;
            for (auto relation : authored::relations(key, relation_scope)) {
                relation["component_owner"]=component.component;
                if (d.ambiguous) relation["control_candidate"] = false;
                if (relation.value("control_candidate", false)) {
                    auto target = devices.find(relation.at("target").get<Id>());
                    if (target != devices.end() && !target->second.ambiguous) {
                        const auto &other = target->second;
                        relation["resolved"] = true;
                        bool action=false,control_action=false;
                        for(const auto &a:d.actions)if(a.target==relation.at("target").get<Id>() &&
                            a.component==relation.at("component").get<unsigned>()){action=true;control_action |= !a.lift_call_only;}
                        relation["relation"] = control_action && (capability_behavior(other.capabilities,"gate") ||
                            capability_behavior(other.capabilities,"stateful_surface"))?"control":
                            action && capability_behavior(other.capabilities,"lift_transport")?"call-lift":
                            d.paths.contains("rope") && other.paths.contains("rope")?"paired-endpoint":"dependency";
                        if(!action && !d.paths.contains("rope"))relation["control_candidate"]=false;
                        relation["conditions"] = authored::conditions(relation_scope);
                    } else relation["resolved"] = false;
                }
                scene.mechanism_graph["relations"].push_back(std::move(relation));
            }
            }
        } else {
            node["parsed"] = false;
            node["issues"].push_back("script-instance-awaiting-runtime-binding");
        }
        scene.mechanism_graph["nodes"].push_back(std::move(node));
    }
    // Discovery uses the complete registry; presentation keeps its compact list.
    for(auto &mark:scene.mechanisms) {
        const auto key=authored::marker_key(mark);
        if(auto it=devices.find(key);key && it!=devices.end()) {
            mark["navigation_id"]=key;
            mark["navigation_kind"]=it->second.kind;
        }
    }
    if (resolve && models) {
        try {
            for (auto &[id, d] : devices) {
                const bool manual_transport=capability_semantic(d.capabilities,"callable_waypoints");
                const bool automatic_transport=capability_semantic(d.capabilities,"enabled_curve_motion");
                const bool transport=(automatic_transport || manual_transport) &&
                    component_with_semantic(d.capabilities,"curve_configuration");
                const bool gate=capability_semantic(d.capabilities,"binary_door");
                const bool two_state=capability_semantic(d.capabilities,"two_state_view");
                const bool surface=capability_behavior(d.capabilities,"stateful_surface");
                if(!d.parsed || d.ambiguous || (!transport && !gate && !surface))continue;
                cancellation(cancel);
                try {
                    auto [path, factor, envelope] = models->model(d.capabilities.model, gate);
                    Point scale{d.scale.x * factor, d.scale.y * factor, d.scale.z * factor};
                    if(std::abs(d.capabilities.model_scale-1.f)>.000001f)
                        scale={d.scale.x*d.capabilities.model_scale,d.scale.y*d.capabilities.model_scale,d.scale.z*d.capabilities.model_scale};
                    if(two_state) {
                        int closed_state=0,open_state=1;
                        auto projection=resolve_gate_projection(models->state_graph(d.capabilities.model),{{"state",0}},{{"state",1}});
                        if(!projection.at("verified").get<bool>()) {
                            auto reverse=resolve_gate_projection(models->state_graph(d.capabilities.model),{{"state",1}},{{"state",0}});
                            if(reverse.at("verified").get<bool>()) {projection=std::move(reverse);closed_state=1;open_state=0;}
                        }
                        if(projection.at("verified").get<bool>()) {
                            Connection bound{"door",id,0,{d.position,d.position}};
                            bound.blocker_evidence="authored-MVSC-navigation-obstacle";
                            for(const auto &[key,obstacle]:projection.at("obstacles").items())
                                bound.blockers.push_back(navigation_obstacle_box(obstacle,d.position,d.rotation,scale));
                            for(auto &cap:d.capabilities.capabilities)if(cap.semantic=="two_state_view") {
                                cap.runtime="navigation";
                                cap.predicates={{"geometry_state_binding_verified",true},{"model",names.lookup(d.capabilities.model)},
                                    {"open_state",open_state},{"closed_state",closed_state},{"open_view",projection.at("open_view")},
                                    {"closed_view",projection.at("closed_view")}};
                                cap.evidence["geometry_binding"]=projection;
                            }
                            for(auto &node:scene.mechanism_graph["nodes"])if(node.at("id").get<Id>()==id) {
                                node["capabilities"]=d.capabilities.capabilities;node["gate_geometry"]=projection;
                            }
                            scene.connections.push_back(std::move(bound));continue;
                        }
                        for(auto &node:scene.mechanism_graph["nodes"])if(node.at("id").get<Id>()==id)
                            node["issues"].push_back("navigation-obstacle-binding:"+projection.at("reason").get<std::string>());
                    }
                    if(transport) {
                        require(!(manual_transport && automatic_transport),"Conflicting manual and automatic platform motion");
                        require(d.path.size()>=2 && d.path.size()<=64,"Missing verified platform spline");
                        const auto &config=*component_with_semantic(d.capabilities,"curve_configuration");
                        auto mode=authored::integer(config.properties,"curve_move_mode");
                        auto direction=authored::integer(config.properties,"curve_move_direction");
                        require(mode && *mode==(manual_transport?0u:2u) && direction && *direction==0,
                                "Unsupported platform motion mode or tangent rotation");
                        auto nodes=authored::unique(config.properties,"curve_node_index_list");
                        if(auto waits=authored::unique(config.properties,"wait_for_nearby_list")) {
                            require(waits->type==2,"Unknown nearby-wait policy");
                            for(const auto &v:waits->values)require(v.bits==0,"Proximity-gated platform unsupported");
                        }
                        Connection link{"platform",id};
                        PlatformBody body;
                        if(manual_transport) {
                            require(nodes && nodes->type==4 && nodes->values.empty(),
                                    "Manual state/knot motion with custom stop sequence unsupported");
                            auto reverse=authored::unique(config.properties,"curve_is_reverse");
                            require(reverse && reverse->type==1 && reverse->values.size()==1 && reverse->values[0].bits==0,
                                    "Reversed manual platform spline unsupported");
                            auto manual=component_with_semantic(d.capabilities,"callable_waypoints");
                            require(manual!=nullptr,"Ambiguous manual platform component");
                            auto first=authored::integer(manual->properties,"min_state");
                            auto last=authored::integer(manual->properties,"max_state");
                            require(first && last && *first<*last && *last<d.path.size(),
                                    "Manual platform state range does not index its spline knots");
                            body=platform_body(resolve(path),path,dependency,d.path[size_t(*first)],d.rotation,scale,cancel);
                            link=manual_platform_poses(id,d.path,int(*first),int(*last),std::move(body.collision),body.standing_collision);
                        } else {
                            require(nodes && nodes->type==4 && nodes->values.size()>=2 && nodes->values.size()<=64,
                                    "Missing configured platform stop sequence");
                            auto start=authored::integer(config.properties,"curve_start_index");
                            auto target=authored::integer(config.properties,"curve_target_index");
                            require(start && target && nodes->values.front().bits==*start && nodes->values.back().bits==*target,
                                    "Platform sequence disagrees with native start/target");
                            link.platform_motion="automatic_ping_pong";
                            std::set<size_t> seen;
                            size_t previous=0;
                            for(const auto &v:nodes->values) {
                                auto index=size_t(v.bits);
                                require(v.bits<d.path.size() && seen.insert(index).second,"Invalid platform knot index");
                                if(!link.points.empty())
                                    require(index+1==previous || previous+1==index ||
                                                (d.spline_closed && ((previous==0 && index+1==d.path.size()) ||
                                                                    (index==0 && previous+1==d.path.size()))),
                                            "Skipping intermediate spline knots unsupported");
                                previous=index;link.points.push_back(d.path[index]);
                                link.platform_state_indices.push_back(int(index));
                            }
                            for(int i=1;i<int(link.points.size());++i) {
                                link.platform_legs.push_back({i-1,i});link.platform_legs.push_back({i,i-1});
                            }
                            body=platform_body(resolve(path),path,dependency,link.points.front(),d.rotation,scale,cancel);
                            platform_pose_geometry(link,std::move(body.collision),body.standing_collision);
                        }
                        for(auto &node:scene.mechanism_graph["nodes"])if(node.at("id").get<Id>()==id)
                            node["platform_geometry"]={{"evidence","complete-MultiCollider-cooked-physics"},
                                {"motion",manual_transport?"state-index-fixed-orientation-straight-spline":"PingPong-fixed-orientation-straight-spline"},
                                {"model",path},{"state_indices",link.platform_state_indices},
                                {"surface_candidates",link.platform_decks.front().size()},{"collision_triangles",link.platform_collision.size()/3},
                                {"body",std::move(body.evidence)},{"requires_footprint_and_body_clearance",true}};
                        scene.connections.push_back(std::move(link));continue;
                    }
                    if (gate) {
                        Connection gate{"door", id, 0, {d.position, d.position}};
                        if (!envelope.is_null()) {
                            gate.blockers = {door_envelope(envelope, d.position, d.rotation, scale)};
                            gate.blocker_evidence = "authored-model-envelope";
                        } else {
                            gate.blockers = door_volumes(resolve(path), d.position, d.rotation, scale, true);
                            gate.blocker_evidence = "prefab-box-colliders";
                        }
                        scene.connections.push_back(std::move(gate));
                        continue;
                    }
                    auto geometry = bridge_navigation(resolve(path), resolve, d.position, d.rotation, scale, false, true);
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
                    scene.warnings.push_back(d.kind + " " + std::to_string(id) + " omitted: " + e.what());
                    for(auto &node:scene.mechanism_graph["nodes"])
                        if(node.at("id").get<Id>()==id)node["issues"].push_back(std::string("capability-geometry: ")+e.what());
                }
            }
        } catch (const std::exception &e) {
            scene.warnings.push_back(std::string("Interactive templates unavailable: ") + e.what());
        }
    }
    bind_manual_transports(scene,cancel);
    for (const auto &link : scene.connections) {
        if (link.kind == "control" || link.kind == "door") continue;
        if (link.platform_motion=="callable_waypoints" && link.platform_legs.empty()) continue;
        Json points = Json::array();
        for (auto p : link.points) points.push_back(coordinates(p));
        scene.mechanism_graph["relations"].push_back({{"source", link.source}, {"target", link.target},
            {"relation", "movement"}, {"family", link.kind}, {"points", std::move(points)},
            {"requires_runtime_state", true}, {"geometry", link.kind == "bridge" ? "authored-navigation-surface" : "authored-path"}});
    }
}
void to_json(Json &j, const ManualPlatformAccess &access) {
    Json regions=Json::array();
    for(const auto &region:access.regions)
        regions.push_back({{"center",coordinates(region.center)},
            {"axes",{coordinates(region.axes[0]),coordinates(region.axes[1]),coordinates(region.axes[2])}}});
    j={{"id",access.id},{"script_id",access.script_id},{"slot_id",access.slot_id},
       {"operation_id",access.operation_id},{"from",access.from},{"to",access.to},
       {"position",coordinates(access.position)},{"regions",std::move(regions)},
       {"binding",access.binding},{"source",access.source},{"operation_component",access.operation_component},
       {"conditional",access.conditional},{"operation_region",access.operation_region}};
}
void from_json(const Json &j, ManualPlatformAccess &result) {
    ManualPlatformAccess access;
    access.id=j.at("id");access.script_id=j.at("script_id");access.slot_id=j.at("slot_id");
    access.operation_id=j.at("operation_id");access.from=j.at("from");access.to=j.at("to");
    access.position=point(j.at("position"));access.binding=j.at("binding");
    access.source=j.at("source");access.operation_component=j.at("operation_component");
    access.conditional=j.at("conditional");
    require(access.id && access.script_id && access.operation_id && access.from>=0 && access.to>=0 &&
                access.from<64 && access.to<64 && access.from!=access.to && access.conditional &&
                !access.binding.empty() && !access.source.empty() && !access.operation_component.empty(),
            "Invalid directed manual platform operation");
    const auto &regions=j.at("regions");
    require(regions.is_array() && regions.size()<=128,"Invalid manual operation regions");
    if(!regions.empty()) {
        Json volume={{"kind","door"},{"source",access.id},{"target",0},
                     {"points",{coordinates(access.position),coordinates(access.position)}},
                     {"buttons",Json::array()},{"blockers",regions}};
        access.regions=volume.get<Connection>().blockers;
    }
    access.operation_region=j.value("operation_region",Json::object());
    require(access.operation_region.is_object(),"Invalid manual operation region");
    if(!access.operation_region.empty()) {
        const auto &region=access.operation_region;
        require(region.value("shape",std::string{})=="sphere" &&
                    region.value("space",std::string{})=="world-player-body" &&
                    !region.value("direction_checks",true),"Unsupported manual operation region");
        point(region.at("center"));
        auto radius=region.at("radius").get<float>();
        require(std::isfinite(radius) && radius>0 && radius<=100,"Invalid manual operation radius");
    }
    result=std::move(access);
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
    if (link.kind == "door") {
        j["blocker_evidence"] = link.blocker_evidence;
        j["blockers"] = Json::array();
        for (const auto &b : link.blockers)
            j["blockers"].push_back(
                {{"center", coordinates(b.center)},
                 {"axes", {coordinates(b.axes[0]), coordinates(b.axes[1]), coordinates(b.axes[2])}}});
    }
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
    if (!link.platform_decks.empty()) {
        if(!link.platform_motion.empty())j["platform_motion"]=link.platform_motion;
        if(!link.platform_state_indices.empty())j["platform_state_indices"]=link.platform_state_indices;
        j["platform_decks"] = Json::array();
        for (const auto &deck : link.platform_decks) {
            Connection pose{"bridge", link.source}; pose.deck = deck;
            j["platform_decks"].push_back(Json(pose).at("deck"));
        }
        j["platform_legs"] = link.platform_legs;
        if (!link.platform_collision.empty()) {
            j["platform_collision"] = Json::array();
            for (auto p : link.platform_collision) j["platform_collision"].push_back(coordinates(p));
        }
        j["platform_access"]=link.platform_access;
    }
    if(!link.deck_collision.empty()) {
        j["deck_collision"]=Json::array();
        for(auto p:link.deck_collision)j["deck_collision"].push_back(coordinates(p));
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
    if (result.kind == "door") {
        require(result.source != 0, "Missing door identity");
        result.blocker_evidence = j.value("blocker_evidence", "");
        const auto &boxes = j.at("blockers");
        require(boxes.is_array() && !boxes.empty() && boxes.size() <= 128, "Invalid door blockers");
        for (const auto &b : boxes) {
            require(b.at("axes").size() == 3, "Invalid door axes");
            DoorVolume v{point(b.at("center")),
                         {point(b.at("axes")[0]), point(b.at("axes")[1]), point(b.at("axes")[2])}};
            for (auto a : v.axes)
                require(distance(a, {}) > .0001f && distance(a, {}) < 500, "Invalid door extent");
            for (int x = 0; x < 3; ++x)
                for (int y = x + 1; y < 3; ++y) {
                    auto a = v.axes[x], other = v.axes[y];
                    require(std::abs(a.x * other.x + a.y * other.y + a.z * other.z) <
                                .001f * distance(a, {}) * distance(other, {}),
                            "Nonorthogonal door axes");
                }
            result.blockers.push_back(v);
        }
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
    if (j.contains("platform_decks") || j.contains("platform_legs") || j.contains("platform_motion") ||
        j.contains("platform_state_indices") || j.contains("platform_access")) {
        require(result.kind == "platform" && result.source != 0, "Unexpected platform geometry");
        const auto &decks = j.at("platform_decks");
        require(decks.is_array() && decks.size() == result.points.size() && decks.size() <= 64,
                "Invalid platform pose count");
        size_t faces = 0;
        for (const auto &deck : decks) {
            Json pose = {{"kind","bridge"},{"source",result.source},{"target",0},
                         {"points",j.at("points")},{"buttons",Json::array()},
                         {"deck",deck},{"snap_extent",{.5,1.,.5}}};
            auto geometry = pose.get<Connection>();
            faces += geometry.deck.size();
            require(faces <= 65536, "Platform geometry budget exceeded");
            result.platform_decks.push_back(std::move(geometry.deck));
        }
        const auto &legs = j.at("platform_legs");
        require(legs.is_array() && legs.size() <= 128, "Invalid platform leg count");
        std::set<std::array<int,2>> seen;
        for (const auto &leg : legs) {
            auto pair = leg.get<std::array<int,2>>();
            require(pair[0] >= 0 && pair[1] >= 0 && pair[0] != pair[1] &&
                        size_t(pair[0]) < decks.size() && size_t(pair[1]) < decks.size() && seen.insert(pair).second,
                    "Invalid directed platform leg");
            result.platform_legs.push_back(pair);
        }
        if (j.contains("platform_collision")) {
            const auto &mesh = j.at("platform_collision");
            require(mesh.is_array() && !mesh.empty() && mesh.size()%3==0 && mesh.size()<=300000,
                    "Invalid platform body mesh");
            for (const auto &p : mesh) result.platform_collision.push_back(point(p));
        }
        result.platform_motion=j.value("platform_motion",std::string{});
        require(result.platform_motion.empty() || result.platform_motion=="automatic_ping_pong" ||
                    result.platform_motion=="callable_waypoints","Unknown platform motion contract");
        if(j.contains("platform_state_indices")) {
            result.platform_state_indices=j.at("platform_state_indices").get<std::vector<int>>();
            require(result.platform_state_indices.size()==decks.size(),"Invalid platform state mapping");
            std::set<int> states;
            for(auto state:result.platform_state_indices)
                require(state>=0 && state<64 && states.insert(state).second,"Invalid platform state index");
        }
        const bool manual=result.platform_motion=="callable_waypoints";
        if(manual)require(result.platform_state_indices.size()==decks.size() && !result.platform_collision.empty(),
                          "Incomplete manual platform pose geometry");
        if(j.contains("platform_access")) {
            const auto &accesses=j.at("platform_access");
            require(accesses.is_array() && accesses.size()<=128 && (manual || accesses.empty()),
                    "Invalid manual platform access collection");
            std::set<Id> operations;
            for(const auto &entry:accesses) {
                auto access=entry.get<ManualPlatformAccess>();
                require(operations.insert(access.operation_id).second && seen.contains({access.from,access.to}),
                        "Manual operation has duplicate identity or no matching directed leg");
                result.platform_access.push_back(std::move(access));
            }
        }
        if(manual)for(const auto &leg:result.platform_legs) {
            bool covered=false;
            for(const auto &access:result.platform_access)covered|=access.from==leg[0] && access.to==leg[1];
            require(covered,"Manual platform leg has no departure operation");
        }
    }
    if(j.contains("deck_collision")) {
        const auto &mesh=j.at("deck_collision");
        require(result.kind=="bridge" && mesh.is_array() && !mesh.empty() && mesh.size()%3==0 && mesh.size()<=300000,
                "Invalid conditional deck body mesh");
        for(const auto &p:mesh)result.deck_collision.push_back(point(p));
    }
    link = std::move(result);
}
} // namespace endfield_map::assets
