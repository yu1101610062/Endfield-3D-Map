#include "interactive_capabilities.hpp"
#include <bit>
#include <cmath>
#include <set>
#include <algorithm>

namespace endfield_map::assets {
namespace {
namespace a=mechanisms::authoring;
#include "interactive_capabilities_schema.inc"
const Json &schema() {
    static const Json table=[] { std::string text;for(auto part:capability_schema_parts)text+=part;return Json::parse(text); }();
    return table;
}
const Json *registration(unsigned tag) {
    static const std::map<unsigned,const Json *> rows=[] {
        std::map<unsigned,const Json *> out;
        for(const auto &row:schema().at("components"))out.emplace(row.at("tag").get<unsigned>(),&row);
        return out;
    }();
    auto it=rows.find(tag);return it==rows.end()?nullptr:it->second;
}
std::string token_text(const Json &j) {
    return j.is_object() && j.contains("text") && j["text"].is_string()?j["text"].get<std::string>():std::string{};
}
class WireReader {
    Cursor r;
    const a::Lookup &lookup;
    size_t budget=1000000;
    unsigned width(const std::string &name) {
        const auto &type=schema().at("types").at(name);auto kind=type.at("kind").get<std::string>();
        if(kind=="enum")return width(type.at("value"));
        if(kind=="bool" || kind=="i8" || kind=="u8")return 1;
        if(kind=="char" || kind=="i16" || kind=="u16")return 2;
        if(kind=="i32" || kind=="u32" || kind=="f32")return 4;
        if(kind=="i64" || kind=="u64" || kind=="f64")return 8;
        return 0;
    }
    size_t count() {auto n=r.get<std::int32_t>();require(n>=-1 && n<=65536,"Invalid capability collection size");return size_t(std::max(0,n));}
    bool flag() {auto b=r.get<std::uint8_t>();require(b<=1,"Invalid capability Boolean");return b!=0;}
    template<class T> Json floating() {auto n=r.get<T>();require(std::isfinite(n),"Nonfinite capability field");return n;}
    Json value(const std::string &name,unsigned depth) {
        require(depth<96 && budget--,"Capability wire budget exceeded");
        const auto &type=schema().at("types").at(name);
        auto kind=type.at("kind").get<std::string>();
        if(name=="Beyond.Gameplay.BaseComponentData") {
            auto offset=r.pos;unsigned tag=r.get<std::uint8_t>();
            if(tag==255)return nullptr;
            if(tag==250)tag=r.get<std::uint16_t>();
            auto row=registration(tag);
            if(!row)throw std::runtime_error("Unregistered component union "+std::to_string(tag));
            auto data=value(row->at("wire_type"),depth+1);
            return {{"union_tag",tag},{"offset",offset},{"end",r.pos},{"fields",std::move(data)}};
        }
        if(kind=="union") {
            const auto offset=r.pos;unsigned tag=r.get<std::uint8_t>();
            if(tag==255)return nullptr;
            if(tag==250)tag=r.get<std::uint16_t>();
            const auto &rows=schema().at("unions").at(type.at("registry").get<std::string>());
            const Json *row=nullptr;
            for(const auto &candidate:rows)if(candidate.at("tag")==tag){row=&candidate;break;}
            if(!row)throw std::runtime_error("Unregistered nested union "+name+":"+std::to_string(tag));
            auto fields=value(row->at("wire_type"),depth+1);
            return {{"union_tag",tag},{"data_type",row->at("data_class")},{"offset",offset},{"end",r.pos},
                    {"fields",std::move(fields)}};
        }
        if(kind=="unmanaged") {
            const auto start=r.pos;
            const auto size=type.at("size").get<unsigned>();
            require(size<=256 && size<=r.data.size()-start,"Invalid unmanaged capability layout");
            Json record=Json::object();
            for(const auto &f:type.at("fields")) {
                const auto offset=f.at("offset").get<unsigned>();require(offset<size,"Invalid unmanaged field offset");
                r.seek(start+offset);record[f.at("name").get<std::string>()]=value(f.at("type"),depth+1);
                require(r.pos<=start+size,"Unmanaged capability field overflow");
            }
            r.seek(start+size);return record;
        }
        if(kind=="bool")return flag();
        if(kind=="i8")return r.get<std::int8_t>();
        if(kind=="u8")return r.get<std::uint8_t>();
        if(kind=="i16")return r.get<std::int16_t>();
        if(kind=="u16" || kind=="char")return r.get<std::uint16_t>();
        if(kind=="i32")return r.get<std::int32_t>();
        if(kind=="u32")return r.get<std::uint32_t>();
        if(kind=="i64")return r.get<std::int64_t>();
        if(kind=="u64")return r.get<std::uint64_t>();
        if(kind=="f32")return floating<float>();
        if(kind=="f64")return floating<double>();
        if(kind=="string") {
            auto index=r.get<unsigned>();
            return {{"index",index},{"text",index==UINT32_MAX || index==UINT32_MAX-1?Json():Json(lookup(index))}};
        }
        if(kind=="utf8_string32") {
            const auto size=r.get<std::int32_t>();
            if(size==-1)return nullptr;
            require(size>=0 && size<=16*1024*1024,"Invalid inline string length");
            auto text=r.text(size);
            // A custom native formatter can store inline UTF-8 rather than a
            // pool token. Keep its text without interpreting it as an action.
            (void)Json(text).dump(); // Strict UTF-8 validation before publication.
            return text;
        }
        if(kind=="enum")return value(type.at("value"),depth+1);
        if(kind=="animation_curve") {
            auto header=r.get<std::uint8_t>();if(header==255)return nullptr;
            require(header==3,"Invalid AnimationCurve object header");
            Json curve={{"pre_wrap",r.get<std::int32_t>()},{"post_wrap",r.get<std::int32_t>()},
                        {"keys",Json::array()}};
            for(size_t n=count();n;--n) {
                Json key=Json::object();
                for(auto name:{"time","value","in_tangent","out_tangent"})key[name]=floating<float>();
                key["weighted_mode"]=r.get<std::int32_t>();
                key["in_weight"]=floating<float>();key["out_weight"]=floating<float>();
                curve["keys"].push_back(std::move(key));
            }
            return curve;
        }
        if(kind=="vector") {
            auto n=type.at("size").get<unsigned>();require(n>=2 && n<=4,"Unsupported vector size");
            Json v=Json::object();constexpr const char *keys[]={"x","y","z","w"};
            for(unsigned i=0;i<n;++i)v[keys[i]]=floating<float>();return v;
        }
        if(kind=="list") {
            auto element=type.at("element").get<std::string>();
            if(schema().at("types").at(element).at("kind")=="property") {
                if(Cursor(r.data.subspan(r.pos)).get<std::int32_t>()==-1) {r.skip(4);return Json::array();}
                return a::read_properties(r,lookup,"template-wire",0,"template");
            }
            Json list=Json::array();for(size_t n=count();n;--n)list.push_back(value(element,depth+1));return list;
        }
        if(kind=="field_map" || kind=="map") {
            Json pairs=Json::array();
            // SerializeFieldDictionary.DeserializeV2 uses an object/null
            // prefix, not a Boolean: 0 still has a following item count.
            if(kind=="field_map" && r.get<std::uint8_t>()==255)return pairs;
            for(size_t n=count();n;--n) {
                const auto start=r.pos;
                auto key=value(type.at("key"),depth+1), entry=value(type.at("value"),depth+1);
                if(type.contains("entry_stride")) {
                    const auto stride=type.at("entry_stride").get<unsigned>();
                    require(width(type.at("key")) && width(type.at("value")) && stride<=256 &&
                            r.pos-start<=stride,"Invalid unmanaged dictionary layout");
                    r.seek(start+stride);
                }
                pairs.push_back({std::move(key),std::move(entry)});
            }
            return pairs;
        }
        if(kind=="optional") {
            auto inner=type.at("value").get<std::string>();auto size=width(inner);
            if(!size)require(r.get<std::uint8_t>()==2,"Invalid reference optional");
            bool enabled=flag();if(size)r.skip(size-1);
            return {{"enabled",enabled},{"value",value(inner,depth+1)}};
        }
        if(kind=="object") {
            auto members=r.get<std::uint8_t>();if(members==255)return nullptr;
            const auto &fields=type.at("fields");
            if(members!=fields.size())throw std::runtime_error("Object schema mismatch for "+name);
            Json object=Json::object();
            for(const auto &f:fields)object[f.at("name").get<std::string>()]=value(f.at("type"),depth+1);
            return object;
        }
        // Unknown native references must not be treated as empty objects: the
        // stream has no universal record length with which to skip them.
        throw std::runtime_error("Unsupported wire type "+name);
    }
  public:
    WireReader(View b,const a::Lookup &l):r(b),lookup(l){}
    Json run(bool variant,bool instance=false,bool script=false,bool brief=false) {
        try {
            auto out=value(schema().at(brief?"script_brief":script?"script":instance?"instance":variant?"variant":"root"),0);
            if(instance || brief)out["_bytes"]=r.pos;
            else require(r.pos==r.data.size(),"Trailing interactive template bytes");return out;
        } catch(const std::exception &e) {
            throw std::runtime_error(std::string(e.what())+" at byte "+std::to_string(r.pos));
        }
    }
};
a::Properties properties(const Json &rows,unsigned component,std::string source,std::string layer) {
    a::Properties out;
    require(rows.is_array(),"Invalid capability property list");
    for(const auto &j:rows) {
        a::Property p; p.key=j.at("key");p.type=j.at("type");p.component=component;p.source=source;p.layer=layer;
        if(j.contains("key_index"))p.key_index=j.at("key_index").get<unsigned>();
        for(const auto &v:j.at("values")) {
            a::Atom atom{v.at("bits").get<std::uint64_t>(),v.at("string_index").get<unsigned>()};
            if(v.contains("text") && v["text"].is_string())atom.text=v["text"].get<std::string>();p.values.push_back(std::move(atom));
        }
        out.push_back(std::move(p));
    }
    return out;
}
void append(a::Properties &dest,a::Properties src) {dest.insert(dest.end(),std::make_move_iterator(src.begin()),std::make_move_iterator(src.end()));}
}
unsigned interactive_schema_resource_version() {return schema().at("resource_version");}
Json interactive_schema_identity() {
    return {{"schema",schema().at("schema")},{"resource_version",schema().at("resource_version")},
            {"metadata_sha256",schema().at("metadata_sha256")},{"assembly_sha256",schema().at("assembly_sha256")},
            {"source",schema().at("source")},{"component_count",schema().at("components").size()},
            {"type_count",schema().at("types").size()}};
}
Json read_interactive_wire(View bytes,const a::Lookup &lookup,bool variant) {return WireReader(bytes,lookup).run(variant);}
Json read_interactive_instance_wire(View bytes,const a::Lookup &lookup) {return WireReader(bytes,lookup).run(false,true);}
Json read_interactive_script_wire(View bytes,const a::Lookup &lookup) {return WireReader(bytes,lookup).run(false,false,true);}
Json read_interactive_script_brief_wire(View bytes,const a::Lookup &lookup) {return WireReader(bytes,lookup).run(false,false,false,true);}
std::optional<LiftCallBinding> lift_call_binding(const InteractiveComponent &component,std::string &unknown) {
    unknown.clear();
    if(component.component!="Beyond.Gameplay.Core.InteractiveLifterButtonComponent")return {};
    const auto *target=a::unique(component.properties,"target");
    if(!target || target->type!=13 || target->values.size()!=1 || !target->values[0].bits ||
            target->values[0].bits==UINT64_MAX) {
        unknown="unproved-lift-call-target";return {};
    }
    size_t floor=0; // Exact native TryGetValue<int> missing-key default for this component.
    if(std::any_of(component.properties.begin(),component.properties.end(),[](const auto &p){return p.key=="target_state";})) {
        auto value=a::integer(component.properties,"target_state");
        if(!value || *value>255) {unknown="unproved-lift-call-floor";return {};}
        floor=size_t(*value);
    }
    return LiftCallBinding{target->values[0].bits,floor};
}
std::vector<Point> launch_destinations(const InteractiveCapabilities &all,const InteractiveComponent &component,
                                     std::string &unknown) {
    unknown.clear();
    if(mechanisms::component_semantic(component.component)!="interaction_launch")return {};
    if(component.component=="Beyond.Gameplay.Core.JumpMachineComponent") {
        // JumpMachine.get_targetPosition reads Entity.properties; get_freeJump
        // reads this component's property store. The shared Base.CalcSpeed uses
        // the target only for fixed-target mode (native evidence in research).
        const auto *free=a::unique(component.properties,"free_jump");
        if(!free || free->type!=1 || free->values.size()!=1 || free->values[0].bits!=0) {
            unknown="launch-fixed-target-mode-unproved";return {};
        }
        return a::points(all.entity_properties,"target_position");
    }
    return a::points(component.properties,"target_position");
}
InteractiveCapabilities interactive_capabilities(View bytes,unsigned root,unsigned selected,const a::Lookup &lookup,
    const a::Properties &instance,std::string source,unsigned version) {
    InteractiveCapabilities out;
    if(version!=interactive_schema_resource_version()) {
        out.unknowns.push_back("component-schema-resource-version-mismatch");return out;
    }
    Json tree;
    try {tree=read_interactive_wire(bytes,lookup);}catch(const std::exception &e){out.unknowns.push_back(e.what());return out;}
    require(tree.at("id").at("index").get<unsigned>()==root && tree.at("name").at("index").get<unsigned>()==root,
            "Interactive template identity mismatch");
    const Json *variant=nullptr;
    if(selected!=root) {
        for(const auto &pair:tree.at("templateVariant"))if(pair.at(0).at("index").get<unsigned>()==selected) {
            require(!variant,"Duplicate selected template variant");variant=&pair.at(1);
        }
        if(!variant){out.unknowns.push_back("selected-template-variant-missing");return out;}
    }
    std::set<unsigned> component_ids;
    std::set<std::string> variant_keys;
    for(const auto &record:tree.at("componentList")) {
        if(record.is_null())continue;
        const auto &row=*registration(record.at("union_tag"));
        InteractiveComponent c;c.union_tag=record.at("union_tag");c.data_type=row.at("data_class");c.component=row.value("component","");
        if(row.contains("interactive_component_type"))c.component_index=row.at("interactive_component_type").get<unsigned>();
        c.key=row.value("interactive_component_key","");c.fields=record.at("fields");
        if(row.value("component_key_identity_conflict",false)) {
            c.key.clear();out.unknowns.push_back("component-key-identity-conflict:"+c.component);
        }
        c.evidence={{"union_tag",c.union_tag},{"offset",record.at("offset")},{"end",record.at("end")},
                    {"data_type",c.data_type},{"registry_va",row.at("evidence_va")},
                    {"component_definition_attribute_offset",row.value("component_definition_attribute_offset",0u)}};
        if(c.component_index){c.evidence["component_index"]=*c.component_index;component_ids.insert(*c.component_index);}
        if(!c.key.empty())c.evidence["component_key"]=c.key;
        if(c.fields.is_object() && c.fields.contains("propertyList"))
            append(c.properties,properties(c.fields.at("propertyList"),c.component_index.value_or(UINT32_MAX),source,"template"));
        if(variant && !c.key.empty())for(const auto &pair:variant->at("componentDiffProperties"))
            if(token_text(pair.at(0))==c.key) {
                variant_keys.insert(c.key);
                append(c.properties,properties(pair.at(1).at("value"),c.component_index.value_or(UINT32_MAX),source,"variant"));
            }
        if(c.component_index)for(const auto &p:instance)
            if(p.layer=="instance-component" && p.component==*c.component_index)c.properties.push_back(p);
        if(row.value("model_component",false)) {
            auto model=c.fields.at("modelId").at("index").get<unsigned>();auto scale=c.fields.at("modelScale").get<float>();
            require(std::isfinite(scale) && scale>0 && scale<=100,"Invalid model capability scale");
            require(!out.model || out.model==model,"Conflicting model components");out.model=model;out.model_scale=scale;
        }
        auto cap=mechanisms::component_capability(c.component,source);
        cap.evidence.update(c.evidence);
        if(c.component.empty()) {cap.verified=false;cap.unknown.push_back("runtime-component-identity-unresolved");}
        if(row.value("component_key_identity_conflict",false)) {
            cap.verified=false;cap.runtime="none";cap.unknown.push_back("component-key-identity-conflict");
        }
        out.capabilities.push_back(std::move(cap));
        out.inventory.push_back({{"component",c.component},{"data_type",c.data_type},{"union_tag",c.union_tag},
                                 {"component_index",c.component_index?Json(*c.component_index):Json()},
                                 {"component_key",c.key},{"field_count",c.fields.size()},{"property_count",c.properties.size()},
                                 {"evidence",c.evidence}});
        // CommonPerform registers the owner's integer `state` and forwards it
        // to its model proxy. Custom property data can replace that registration;
        // retain proof of the default contract instead of guessing from a name.
        if(c.component=="Beyond.Gameplay.Core.InteractiveCommonPerformComponent" &&
           c.fields.contains("propertyDataList")) {
            const auto &properties=c.fields["propertyDataList"];
            bool binding=properties.is_null() || properties.is_array();
            if(properties.is_array())for(const auto &property:properties) {
                const auto key=token_text(property.value("propertyName",Json::object()));
                // isProperty routes to the owner blackboard; false routes to
                // custom model inputs. An explicit identical state entry is
                // equivalent to the native default registration.
                if(key.empty() || (key=="state" &&
                   (property.value("isProperty",false)!=true || property.value("propertyType",-1)!=0)))binding=false;
            }
            if(binding)out.inventory.back()["current_state_binding"]={{"property","state"},{"default_registration",true}};
        }
        out.components.push_back(std::move(c));
    }
    if(variant) {
        const auto &model=variant->at("modelId");
        if(model.at("enabled").get<bool>())out.model=model.at("value").at("index").get<unsigned>();
        for(const auto &pair:variant->at("componentDiffProperties")) {
            auto key=token_text(pair.at(0));if(!variant_keys.contains(key))out.unknowns.push_back("unbound-variant-component:"+key);
        }
    }
    for(auto key:{"configProperties","saveProperties","tempProperties","allGlobalSaveProperties","allMapSaveProperties"})
        out.global_properties[key]=tree.at(key);
    // Entity.properties is independent of the component blackboards. Native
    // LoadValue overwrites the same key, in config -> save -> variant -> level order.
    for(auto key:{"configProperties","saveProperties"}) {
        auto incoming=properties(tree.at(key),UINT32_MAX,source+"#"+key,"template");
        for(auto &p:incoming) {
            std::erase_if(out.entity_properties,[&](const auto &old){return old.key==p.key;});
            out.entity_properties.push_back(std::move(p));
        }
    }
    if(variant)append(out.entity_properties,properties(variant->at("diffProperties"),UINT32_MAX,source,"variant"));
    for(auto p:instance)if(p.layer=="instance-entity") {p.component=UINT32_MAX;out.entity_properties.push_back(std::move(p));}
    if(variant)for(auto key:{"diffProperties","globalVarDiff","mapVarDiff"})out.global_properties[std::string("variant_")+key]=variant->at(key);
    std::set<unsigned> unmatched;
    for(const auto &p:instance)if(p.layer=="instance-component" && !component_ids.contains(p.component))unmatched.insert(p.component);
    for(auto index:unmatched)out.unknowns.push_back("instance-properties-without-component-declaration:"+std::to_string(index));
    std::map<std::string,unsigned> semantics;
    for(const auto &c:out.components) {
        auto semantic=std::string(mechanisms::component_semantic(c.component));
        if(!semantic.empty() && ++semantics[semantic]==2)
            out.unknowns.push_back("multiple-component-semantic:"+semantic);
    }
    out.complete=true;return out;
}
const InteractiveComponent *component_with_semantic(const InteractiveCapabilities &data,std::string_view semantic) {
    const InteractiveComponent *found=nullptr;
    for(const auto &c:data.components)if(mechanisms::component_semantic(c.component)==semantic) {
        if(found)return nullptr;found=&c;
    }
    return found;
}
bool capability_behavior(const InteractiveCapabilities &data,std::string_view behavior) {return mechanisms::has_behavior(data.capabilities,behavior);}
bool capability_semantic(const InteractiveCapabilities &data,std::string_view semantic) {return mechanisms::has_semantic(data.capabilities,semantic);}
} // namespace endfield_map::assets
