#pragma once
#include "effect_policy.hpp"
#include "policy.hpp"

namespace endfield_map::mechanisms {
inline std::shared_ptr<const Snapshot> with_effect_states(const Snapshot &base,const QueryPlan &plan,
    const std::vector<Observation> &observed,const std::vector<MapVarObservation> &variables,
    std::uint64_t now,const Snapshot *previous=nullptr) {
    auto next=std::make_shared<Snapshot>(base);
    for(const auto &effect:plan.effects) {
        const Observation *source=nullptr;
        for(const auto &o:observed) if(o.id==effect.source_entity && (!source || o.sampled_ms>source->sampled_ms))source=&o;
        const auto eligibility=evaluate_effect(effect,source,variables,now,plan.scene);
        DeviceState device;
        device.id=effect.id;device.availability=eligibility.availability;
        device.can_activate=eligibility.can_plan_manual;
        device.manual_puzzle=!effect.references.contains("current_state_binding");
        device.manual_action=effect.references.value("manual_action","");
        device.evidence=eligibility.reason;
        // Two entry objects can edit the same model. An observed active
        // editing session keeps all effects of that component conditional.
        if(device.availability==Availability::open)
            for(const auto &o:observed) {
                const auto entry=plan.definitions.find(o.id);
                const bool entry_identity=entry!=plan.definitions.end() && o.data_valid==true &&
                    o.entity_loaded==true && !entry->second.request.template_id.empty() &&
                    o.actual_template==entry->second.request.template_id;
                if(entry_identity && effect_policy_detail::fresh(o.sampled_ms,now) &&
                    o.manual_operation_active==true && effect_policy_detail::activity_matches(effect,o)) {
                    device.availability=Availability::unknown;
                    device.evidence="shared-model-editing-session-active";
                    break;
                }
            }
        auto collision=std::find_if(next->devices.begin(),next->devices.end(),[&](const auto &d){return d.id==device.id;});
        if(collision!=next->devices.end()){collision->availability=Availability::unknown;continue;}
        next->devices.push_back(device);
        if(!source || !effect_policy_detail::geometry_valid(effect) || !device.manual_puzzle)continue;
        Control control;
        control.id=effect.source_entity;control.target=effect.id;control.manual_puzzle=true;
        control.can_activate=eligibility.can_plan_manual;control.evidence=eligibility.reason;
        control.regions=interaction_regions(source->interaction,now,
            effect.references.value("entry_method",""),effect.references.value("entry_component",""));
        if(control.regions.empty() && control.can_activate==TriState::yes) {
            control.can_activate=TriState::unknown;control.evidence="manual-puzzle-operation-region-unconfirmed";
        }
        if(!control.regions.empty()) {
            const auto &r=control.regions.front();
            control.position={r.center[0],r.center[1]-r.body_offset,r.center[2]};
        }
        next->controls.push_back(std::move(control));
    }
    next->revision=previous?previous->revision+!same_semantics(*previous,*next):1;
    return next;
}
} // namespace endfield_map::mechanisms
