#include "operations.hpp"
#include "mechanisms/authoring.hpp"
#include <charconv>
#include <cmath>
namespace endfield_map::assets {
namespace {
std::uint64_t id(const Json &value) {
    if(value.is_number_unsigned())return value.get<std::uint64_t>();
    if(value.is_number_integer()) {auto v=value.get<std::int64_t>();return v>0?std::uint64_t(v):0;}
    if(!value.is_string())return 0;
    const auto &text=value.get_ref<const std::string &>();std::uint64_t out=0;
    auto [end,error]=std::from_chars(text.data(),text.data()+text.size(),out);
    return error==std::errc{} && end==text.data()+text.size()?out:0;
}
bool facts_valid(const Json &facts) {
    if(!facts.is_object() || facts.empty() || facts.size()>64)return false;
    for(const auto &[key,value]:facts.items())
        if(key.empty() || key.size()>256 || !(value.is_boolean() || value.is_number()) ||
           (value.is_number_float() && !std::isfinite(value.get<double>())))return false;
    return true;
}
}
std::vector<OperationEffect> operation_effects(const Json &graph,const Json &inventory,
                                               const Json &source_config,Json &diagnostics) {
    std::set<std::uint64_t> entities;
    for(const auto &entry:inventory) {
        auto key=mechanisms::authoring::marker_key(entry);
        if(!key && entry.contains("entity_id"))key=id(entry["entity_id"]);
        if(key)entities.insert(key);
    }
    std::vector<OperationEffect> result;
    diagnostics={{"schema",1},{"accepted",0},{"unknown",Json::array()}};
    std::set<std::string> conflicts;
    auto binding_key=[](const OperationEffect &e) {
        return std::to_string(e.source)+":"+std::to_string(e.target)+":"+
            e.references.value("entry_component","")+":"+e.references.value("entry_method","")+":"+e.conditions.dump();
    };
    auto accept=[&](std::uint64_t source,const Json &capability,const Json &assignment) {
        const auto target=id(assignment.value("dynamic_entity",Json()));
        const auto facts=assignment.value("future_facts",Json::object());
        const auto condition=assignment.value("conditions",Json::object());
        const auto component=capability.value("component","");
        if(!source || !entities.contains(source) || !target ||
           capability.value("schema",0)!=1 || !capability.value("verified",false) ||
           capability.value("behavior","")!="geometry_effect" ||
           capability.value("semantic","")!="model_facts_assignment" || component.empty() ||
           !facts_valid(facts) || !condition.is_object() || condition.empty()) {
            diagnostics["unknown"].push_back({{"source",source},{"target",target},
                {"reason","effect-assignment-evidence-incomplete"}});return;
        }
        OperationEffect effect;effect.source=source;effect.target=target;effect.facts=facts;
        effect.conditions=condition;effect.reversible=assignment.value("reversible",true);
        effect.references=capability.value("evidence",Json::object());
        effect.references["capability"]=capability;
        effect.references["entry_component"]=component;
        effect.references["entry_method"]=capability.value("entry_method",effect.references.value("entry_method",""));
        effect.references["manual_action"]=capability.value("manual_action",effect.references.value("manual_action",""));
        if(capability.contains("operation_activity"))effect.references["operation_activity"]=capability["operation_activity"];
        const auto key=binding_key(effect);
        if(conflicts.contains(key))return;
        for(auto &old:result)if(binding_key(old)==key) {
            for(const auto &[name,value]:facts.items())
                if(old.facts.contains(name) && old.facts[name]!=value) {
                    conflicts.insert(key);diagnostics["unknown"].push_back({{"source",source},{"target",target},
                        {"reason","conflicting-successful-action-model-facts"}});return;
                }
            old.facts.update(facts);return;
        }
        result.push_back(std::move(effect));
    };
    for(const auto &node:graph.value("nodes",Json::array()))
        for(const auto &capability:node.value("capabilities",Json::array()))
            if(capability.value("behavior","")=="geometry_effect")
                for(const auto &assignment:capability.value("effects",Json::array()))
                    accept(id(node.value("id",Json())),capability,assignment);

    // Native configuration-format adapter. Its observed click action commits
    // mapVal and model state, then exits its exclusive session. Downstream
    // projection consumes the same assignment IR as every component producer.
    const auto rows=source_config.value("paintingScrollConfigDatas",Json::object());
    for(const auto &[key,row]:rows.items()) {
        const auto source=id(key);if(!entities.contains(source))continue;
        Json capability={{"schema",1},{"behavior","geometry_effect"},{"semantic","model_facts_assignment"},
            {"component","Beyond.Gameplay.Core.PaintingScrollComponent"},{"verified",true},{"runtime","inspection"},
            {"source","PaintingScrollConfigTable.paintingObjConfigs"},{"entry_method","_OnClickInteract"},
            {"manual_action","complete-drawing-and-exit-scroll"},
            {"operation_activity",{{"component","Beyond.Gameplay.Core.PaintingScrollComponent"},{"semantic","exclusive_manual_session"}}},
            {"evidence",{{"schema","PaintingScrollConfigTable.paintingObjConfigs"},
                {"entry_binding_evidence","RegisterClickTriggerActions binds _OnClickInteract"},
                {"success_semantics","OnPaintingObjModelStateChanged writes exact map/model state; DoCloseCleanup clears EffectStatus"}}}};
        for(const auto &object:row.value("paintingObjConfigs",Json::array())) {
            const auto variable=object.value("mapVal","");
            if(variable.empty())continue;
            accept(source,capability,{{"dynamic_entity",object.value("decoId",std::uint64_t{})},
                {"conditions",{{"kind","map_var"},{"scope","current-map"},{"key_name",variable},{"compare","eq"},{"value",1}}},
                {"future_facts",{{"state",1},{"EffectStatus",0}}},{"reversible",!object.value("cantBeenClear",false)}});
        }
    }
    std::erase_if(result,[&](const auto &effect){return conflicts.contains(binding_key(effect));});
    diagnostics["accepted"]=result.size();return result;
}
}
