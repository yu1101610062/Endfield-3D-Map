#pragma once
#include "state.hpp"
#include "reader_types.hpp"
#include "assets/scene.hpp"
#include "assets/manual_transports.hpp"
#include "authoring.hpp"
#include <algorithm>
#include <charconv>
#include <map>
#include <memory>

namespace endfield_map::mechanisms {
struct Definition {
    Request request;
    Position position;
};
struct QueryPlan {
    std::string scene;
    std::uint64_t generation = 0;
    std::vector<Request> requests;
    // New operation discovery must not lengthen the freshness cycle of the
    // established navigation devices. Sample these through a separate cursor.
    std::vector<Request> inspection_requests;
    std::vector<assets::EffectGeometry> effects;
    struct ManualTransportOperation {
        std::uint64_t platform=0;
        int from_state=-1,to_state=-1;
        assets::ManualPlatformAccess access;
    };
    // Small operation metadata only; never duplicate transport collision meshes.
    std::vector<ManualTransportOperation> manual_transports;
    std::map<std::uint64_t, Definition> definitions;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> door_controls;
    std::map<std::pair<std::uint64_t, std::uint64_t>, assets::Json> control_conditions;
};
inline std::shared_ptr<const QueryPlan> query_plan(const assets::Json &metadata, std::uint64_t generation) {
    auto plan = std::make_shared<QueryPlan>();
    plan->scene = metadata.value("scene_id", "");
    plan->generation = generation;
    plan->effects=metadata.value("effects",std::vector<assets::EffectGeometry>{});
    std::set<std::uint64_t> current_model_sources;
    for(const auto &effect:plan->effects)
        if(effect.effect_binding_verified && effect.geometry_ready_verified &&
           effect.references.contains("current_state_binding"))current_model_sources.insert(effect.source_entity);
    const auto graph = metadata.value("mechanism_graph", assets::Json::object());
    // The registry includes every interactive, including ordinary props. Only
    // proven capabilities with an explicit polling requirement become requests.
    const auto &entries = graph.contains("nodes") ? graph.at("nodes") :
        metadata.value("mechanisms", assets::Json::array());
    for (const auto &m : entries) {
        const auto capabilities=m.value("capabilities",std::vector<Capability>{});
        const auto id_field=m.find("id");
        auto id=id_field!=m.end() && id_field->is_number_unsigned() ? id_field->get<std::uint64_t>() : std::uint64_t{};
        if(!id && id_field!=m.end() && id_field->is_number_integer() && id_field->get<std::int64_t>()>0)
            id=static_cast<std::uint64_t>(id_field->get<std::int64_t>());
        if(!id) id=authoring::marker_key(m);
        if(!current_model_sources.contains(id) &&
           !std::any_of(capabilities.begin(),capabilities.end(),needs_runtime))continue;
        if(!id || !m.contains("position"))continue;
        const auto p=m.at("position").get<std::array<float,3>>();
        if(!std::all_of(p.begin(),p.end(),[](float x){return std::isfinite(x);}))continue;
        Definition definition{{id,m.value("navigation_kind",m.value("kind","")),m.value("template_id","")},
                              {p[0],p[1],p[2]}};
        definition.request.capabilities=capabilities;
        if(id & (std::uint64_t(1)<<63)) {
            definition.request.script_id=m.value("script_id",std::uint64_t{});
            definition.request.slot_id=m.value("slot_id",0u);
            if(!definition.request.script_id ||
               authoring::script_key(definition.request.script_id,definition.request.slot_id)!=id) continue;
        }
        plan->definitions.emplace(id,std::move(definition));
    }
    for(const auto &[id,definition]:plan->definitions) {
        const bool navigation=std::any_of(definition.request.capabilities.begin(),definition.request.capabilities.end(),
            [](const auto &c){return needs_runtime(c) && c.runtime=="navigation";});
        (navigation?plan->requests:plan->inspection_requests).push_back(definition.request);
    }
    for(const auto &link:metadata.value("connections",assets::Json::array()))try {
        if(link.value("kind","")!="platform" || link.value("platform_motion","")!="callable_waypoints")continue;
        const auto platform=link.at("source").get<std::uint64_t>();
        const auto states=link.at("platform_state_indices").get<std::vector<int>>();
        if(!plan->definitions.contains(platform) || states.size()!=2 || states[0]<0 || states[1]<0 || states[0]==states[1])continue;
        for(const auto &item:link.at("platform_access")) {
            auto access=item.get<assets::ManualPlatformAccess>();
            if(access.from<0 || access.to<0 || access.from==access.to || access.from>=int(states.size()) || access.to>=int(states.size()) ||
               !access.conditional || !plan->definitions.contains(access.id) || access.operation_id==platform || access.operation_id==access.id ||
               access.operation_id!=assets::manual_transport_operation_id(platform,access.id,states[access.from],states[access.to]))continue;
            const auto &r=plan->definitions.at(access.id).request;
            if(!r.script_id || r.script_id!=access.script_id || r.slot_id!=access.slot_id ||
               authoring::script_key(r.script_id,r.slot_id)!=r.id)continue;
            plan->manual_transports.push_back({platform,states[access.from],states[access.to],std::move(access)});
        }
    }catch(const std::exception &) { /* Corrupt/incomplete optional transport stays unavailable. */ }
    // Bound shore controls are navigation-critical, even when their component
    // normally belongs to the slower inspection queue. Keep one request/row.
    std::set<std::uint64_t> manual_buttons;
    for(const auto &operation:plan->manual_transports)manual_buttons.insert(operation.access.id);
    for(auto id:manual_buttons) {
        std::erase_if(plan->inspection_requests,[&](const auto &r){return r.id==id;});
        if(std::none_of(plan->requests.begin(),plan->requests.end(),[&](const auto &r){return r.id==id;}))
            plan->requests.push_back(plan->definitions.at(id).request);
    }
    const auto graph_schema=graph.value("schema",0);
    const bool generic = (graph_schema==1 || graph_schema==2) && graph.contains("relations");
    const auto &links = generic ? graph.at("relations") : metadata.value("connections", assets::Json::array());
    for (const auto &link : links) {
        if (link.value(generic ? "relation" : "kind", "") != "control" ||
            (generic && !link.value("resolved", false)))
            continue;
        auto source = link.value("source", std::uint64_t{}), target = link.value("target", std::uint64_t{});
        auto a = plan->definitions.find(source), b = plan->definitions.find(target);
        if (a != plan->definitions.end() && b != plan->definitions.end() &&
            has_semantic(a->second.request.capabilities,"target_state_action") &&
            (has_behavior(b->second.request.capabilities,"gate") ||
             has_semantic(b->second.request.capabilities,"binary_presence") ||
             has_semantic(b->second.request.capabilities,"two_state_view"))) {
            plan->door_controls.emplace_back(source, target);
            if (generic) plan->control_conditions[{source, target}] = link.value("conditions", assets::Json::object());
        }
    }
    std::sort(plan->door_controls.begin(), plan->door_controls.end());
    plan->door_controls.erase(std::unique(plan->door_controls.begin(), plan->door_controls.end()),
                              plan->door_controls.end());
    return plan;
}
inline bool no_lock(const Observation &o) {
    return o.entity_loaded == true && o.entity_disabled == false && o.entity_released == false &&
           o.root_locked_gameplay == false && o.root_locked_progress == false &&
           o.root_original_locked == false && o.root_completely_uninteractable == false &&
           o.info_locked_gameplay == false && o.has_electric_power != false &&
           o.server_is_locked != true && o.entity_is_locked != true &&
           (o.progress_condition_present == false || o.progress_condition_passes == true) &&
           o.logic_initialized == true && o.logic_started == true && o.logic_released == false &&
           o.logic_hidden == false && o.logic_paused == false && o.logic_enabled != false;
}
// The resource build identifies cached geometry. Device semantics depend on
// the observed template, component and state, even when the build changes.
inline DeviceState classify_component(const Definition &d, const Observation &o, std::uint64_t now,
                                      std::string_view semantic, const assets::Json &predicates) {
    DeviceState result; result.id = d.request.id;
    result.raw_state = o.logic_state.value_or(o.server_state.value_or(-1));
    result.evidence = o.logic_state ? "loaded-client-component" : o.server_state ? "client-server-data" : "unavailable";
    // A streamed-out entity has no BaseEntityData identity to validate. Its
    // resident level record can instead prove the exact id/template and its own
    // auto-name key binding; runtime variable getters supply the value (map
    // variables additionally require IsMapVarSynced).
    // Restrict the fallback to persistent Boolean surfaces whose semantics were
    // verified. A lift floor or platform waypoint does not prove operability.
    const auto persistent_state = o.map_var_binding_verified ? o.map_var_state :
                                  o.global_var_binding_verified ? o.global_var_state : std::nullopt;
    const bool mapvar_identity = result.id && o.id == result.id && o.sampled_ms && now >= o.sampled_ms &&
        now - o.sampled_ms <= 6000 && o.data_valid != false && o.entity_loaded != true && o.level_identity_matches == true &&
        !d.request.template_id.empty() && o.level_template == d.request.template_id &&
        persistent_state &&
        (o.actual_template.empty() || o.actual_template == d.request.template_id) &&
        !o.logic_state && o.component_type.empty() && o.core_type.empty();
    if (mapvar_identity) {
        result.raw_state = *persistent_state;
        result.evidence = o.map_var_binding_verified ? "resident-level-bound-client-mapvar" :
                                                      "resident-level-bound-client-globalvar";
        if (o.server_destroyed == true || o.entity_disabled == true || o.entity_released == true) {
            result.availability = Availability::blocked;
            return result;
        }
        if ((o.server_state && o.server_state != persistent_state) ||
            (o.entity_property_state && o.entity_property_state != persistent_state) ||
            (o.map_var_binding_verified && o.global_var_binding_verified &&
             o.map_var_state != o.global_var_state)) {
            result.evidence = "client-persistent-var-state-conflict";
            return result;
        }
        if (semantic=="binary_presence" && (result.raw_state==0 || result.raw_state==1)) {
            result.permanent_unlock=true;
            result.availability=result.raw_state==1?Availability::open:Availability::closed;
            if(o.map_var_is_locked==true || o.global_var_is_locked==true || o.progress_condition_passes==false)
                result.can_activate=TriState::no;
        } else result.evidence="client-persistent-var-operability-unconfirmed";
        return result;
    }
    if (!result.id || o.id != result.id || !o.sampled_ms || now < o.sampled_ms ||
        now - o.sampled_ms > 6000 || o.data_valid != true || d.request.template_id.empty() ||
        o.actual_template != d.request.template_id) return result;
    if (o.server_destroyed == true || o.entity_disabled == true || o.entity_released == true) {
        result.availability = Availability::blocked;
        return result;
    }
    // A pending state update must not be treated as already applied geometry.
    if ((o.logic_state && o.server_state && *o.logic_state != *o.server_state) ||
        (o.entity_property_state && (o.logic_state || o.server_state) &&
         *o.entity_property_state != result.raw_state))
        return result;
    const auto &type = o.component_type.empty() ? o.core_type : o.component_type;
    const bool loaded = o.entity_loaded == true;
    const bool unlocked = no_lock(o);
    if (unlocked && o.logic_can_interact == true) result.can_activate = TriState::yes;
    else if (o.root_locked_gameplay == true || o.root_locked_progress == true ||
             o.root_original_locked == true || o.info_locked_gameplay == true ||
             o.server_is_locked == true || o.entity_is_locked == true ||
             o.progress_condition_passes == false)
        result.can_activate = TriState::no;
    if (semantic == "binary_door" || semantic == "two_state_view") {
        // Generic two-state cores need an independent model/physics binding.
        // The same core also implements props which are not passage blockers.
        const bool two_state=semantic=="two_state_view";
        const int open_state=two_state?predicates.value("open_state",-1):1;
        const int closed_state=two_state?predicates.value("closed_state",-1):0;
        const auto open_view=predicates.value("open_view","");
        const auto closed_view=predicates.value("closed_view","");
        const bool verified_model=predicates.value("geometry_state_binding_verified",false) &&
            !o.door_model.empty() && predicates.value("model","")==o.door_model &&
            open_state>=0 && open_state<=1 && closed_state>=0 && closed_state<=1 &&
            open_state!=closed_state && !open_view.empty() && !closed_view.empty() && open_view!=closed_view;
        result.can_activate = TriState::unknown;
        if (!loaded || !o.logic_state || (result.raw_state != 0 && result.raw_state != 1) ||
            (type != "Beyond.Gameplay.Core.InteractiveDoorCommonComponent" && !(two_state && verified_model)) ||
            o.logic_initialized != true || o.logic_started != true || o.logic_released != false ||
            o.logic_hidden != false || o.logic_paused != false) {
            result.evidence = "door-state-unconfirmed";
            return result;
        }
        // The target state arrives before its opening animation finishes.
        // Changing only the core field leaves its door collider in place.
        if (two_state && (o.entity_property_state != o.logic_state ||
                          (result.raw_state == open_state &&
                           (o.door_view_settled != true || o.door_view_state != open_view)))) {
            result.evidence = "door-animation-or-state-pending";
            return result;
        }
        result.permanent_unlock = true; // conditional planning only; a later close invalidates the corridor
        if (result.raw_state == closed_state)
            result.availability = Availability::closed;
        if (result.raw_state == open_state)
            result.availability = Availability::open;
        if (o.root_locked_gameplay == true || o.root_locked_progress == true ||
            o.info_locked_gameplay == true || o.server_is_locked == true || o.entity_is_locked == true ||
            o.progress_condition_passes == false)
            result.can_activate = TriState::no;
        else if (o.root_locked_gameplay == false && o.root_locked_progress == false &&
                 o.info_locked_gameplay == false &&
                 (o.progress_condition_present == false || o.progress_condition_passes == true))
            result.can_activate =
                TriState::yes; // may receive a verified control; not permission to click the door
        result.evidence =
            result.can_activate == TriState::no ? "door-condition-locked" : "door-common-client-state";
        return result;
    }
    // A verified persistent component declaration can use resident state.
    // Never let that fallback override a different component we actually saw.
    const bool persistent = !loaded && type.empty() && !o.logic_state && o.server_state.has_value();
    const bool binary_surface=semantic=="binary_presence" &&
        ((loaded && component_semantic(type)==semantic) || persistent);
    if (binary_surface) {
        if (result.raw_state != 0 && result.raw_state != 1) {
            result.can_activate = TriState::unknown;
            return result;
        }
        result.permanent_unlock = true;
        if (result.raw_state == 0) result.availability = Availability::closed;
        if (result.raw_state == 1) result.availability = Availability::open;
        return result;
    }
    // Timed bridges need travel-time validation, so even a currently expanded
    // surface cannot be promised as a persistent connection by this planner.
    if (semantic == "timed_presence") {
        result.evidence = o.expanded ? (*o.expanded ? "timed-expanded" : "timed-retracted") : "timed-unknown";
        return result;
    }
    if (!loaded || !unlocked) return result;
    // These states are floors/positions, not a Boolean open flag. A confirmed
    // callable device remains usable at floor zero; never use state!=0 here.
    if (semantic == "floor_mask") {
        // A floor mask constrains each boarding/alighting pair separately.
        const auto &floors = o.available_list ? o.available_list : o.server_available_list;
        const bool consistent = !o.available_list || !o.server_available_list ||
                                 *o.available_list == *o.server_available_list;
        if (consistent && floors && o.lift_max_floor && *o.lift_max_floor > 1 &&
            floors->size() == static_cast<std::size_t>(*o.lift_max_floor) &&
            std::all_of(floors->begin(), floors->end(), [](int enabled) { return enabled == 0 || enabled == 1; }) &&
            o.logic_state && *o.logic_state >= 0 && *o.logic_state < *o.lift_max_floor) {
            result.availability = Availability::open;
            result.available_stops = *floors;
        }
    } else if (semantic == "callable_waypoints") {
        // ManualMovePlatform receives state changes from an external action.
        // Its current/target knot proves neither a callable player operation
        // nor an automatic return journey. Geometry alone cannot grant travel.
        result.evidence = "manual-platform-command-and-operation-region-unconfirmed";
        const auto binding=predicates.value("manual_transport_binding",assets::Json::object());
        if(binding.is_object() && binding.value("schema",0)==1 &&
           binding.value("platform",std::uint64_t{})==d.request.id &&
           binding.value("script_id",std::uint64_t{}) && binding.value("authority","")=="configuration-association" &&
           !binding.value("source","").empty() && o.resolved_entity_id==d.request.id && o.logic_state) {
            const auto indices=binding.value("state_indices",std::vector<int>{});
            if(indices.size()==2 && indices[0]>=0 && indices[1]>=0 && indices[0]!=indices[1] &&
               (*o.logic_state==indices[0] || *o.logic_state==indices[1])) {
                result.availability=Availability::open;
                result.evidence="manual-platform-configuration-associated-eligible";
            }
        }
    } else if (semantic == "enabled_curve_motion") {
        // Native AutoMovePlatform.OnStart -> _TryAutoMove (RVA 0x7e15a38)
        // compares propertyState with InteractiveLogicBase.STATE_ON. That
        // exact constant is initialized to 1 by .cctor (RVA 0x60eed70).
        // _OnPropertyChanged (RVA 0x7e15780) starts/resumes the custom curve
        // for ON, and pauses its tween otherwise. This is motion permission,
        // never a floor index, player-button offer, or permanent unlock.
        // Geometry extraction must separately prove the spline, endpoints and
        // move mode: auto does not imply a loop or a bidirectional connection.
        if (o.logic_state == 1) {
            result.availability = Availability::open;
            result.evidence = "auto-platform-native-motion-enabled";
        } else if (o.logic_state == 0) {
            result.availability = Availability::closed;
            result.evidence = "auto-platform-native-motion-paused";
        }
    } else if (semantic == "interaction_launch") {
        if (o.logic_can_interact == true) result.availability = Availability::open;
    } else if (semantic == "target_state_action" && o.logic_can_interact == true) {
        result.availability = Availability::open;
    }
    // A lift/platform's floor, motion and current interaction offer are not
    // permanent-unlock controls. Their operability is evaluated above.
    if (semantic=="floor_mask" || semantic=="callable_waypoints" || semantic=="enabled_curve_motion")
        result.can_activate=TriState::unknown;
    return result;
}
// Each required navigation component is evaluated separately. A component's
// 0/1 meaning never leaks into another component on the same entity. Missing
// samples and contradictory declarations remain unknown, not a first-match win.
inline DeviceState classify(const Definition &d,const Observation &o,std::uint64_t now) {
    std::vector<Capability> capabilities;
    for(const auto &c:d.request.capabilities) if(c.runtime=="navigation") capabilities.push_back(c);
    if(capabilities.empty() && d.request.capabilities.empty()) {
        const auto type=o.component_type.empty()?o.core_type:o.component_type;
        auto c=component_capability(type,"observed-runtime-component");
        if(c.runtime=="navigation")capabilities.push_back(std::move(c));
    }
    DeviceState result;result.id=d.request.id;result.evidence="capability-state-unconfirmed";
    bool first=true;
    for(const auto &c:capabilities) {
        DeviceState state;state.id=d.request.id;
        if(usable_declaration(c)) {
            Observation sample=o;
            if(o.entity_loaded==true) {
                const ComponentObservation *matched=nullptr;bool conflict=false;
                for(const auto &observed:o.components) if(observed.requested_component==c.component) {
                    if(matched)conflict=true;
                    matched=&observed;
                }
                if(matched) {
                    static_cast<ComponentObservation&>(sample)=*matched;
                    if(conflict || matched->component_found!=true || matched->component_type!=c.component ||
                       !matched->component_sampled_ms || now<matched->component_sampled_ms ||
                       now-matched->component_sampled_ms>6000)sample.data_valid=false;
                } else if(sample.component_type!=c.component)sample.data_valid=false;
            } else if(!sample.component_type.empty() && sample.component_type!=c.component)sample.data_valid=false;
            state=classify_component(d,sample,now,c.semantic,c.predicates);
        }
        if(first) {result=state;first=false;continue;}
        if(result.availability==Availability::blocked || state.availability==Availability::blocked)
            result.availability=Availability::blocked;
        else if(result.availability==Availability::unknown || state.availability==Availability::unknown)
            result.availability=Availability::unknown;
        else if(result.availability==Availability::closed || state.availability==Availability::closed)
            result.availability=Availability::closed;
        result.can_activate=result.can_activate==TriState::no || state.can_activate==TriState::no ? TriState::no :
            result.can_activate==TriState::yes && state.can_activate==TriState::yes ? TriState::yes : TriState::unknown;
        result.permanent_unlock &= state.permanent_unlock;
        if(result.available_stops!=state.available_stops && !state.available_stops.empty()) {
            if(result.available_stops.empty())result.available_stops=state.available_stops;
            else result.availability=Availability::unknown;
        }
        result.evidence="combined-required-component-capabilities";
    }
    return result;
}
inline bool same_semantics(const Snapshot &a, const Snapshot &b) {
    if (a.scene != b.scene || a.generation != b.generation || a.devices.size() != b.devices.size() ||
        a.controls.size() != b.controls.size()) return false;
    for (std::size_t i = 0; i < a.devices.size(); ++i) {
        const auto &x = a.devices[i]; const auto &y = b.devices[i];
        if (x.id != y.id || x.availability != y.availability || x.can_activate != y.can_activate ||
            x.permanent_unlock != y.permanent_unlock || x.available_stops != y.available_stops ||
            x.manual_puzzle != y.manual_puzzle || x.manual_action != y.manual_action) return false;
    }
    for (std::size_t i = 0; i < a.controls.size(); ++i) {
        const auto &x = a.controls[i]; const auto &y = b.controls[i];
        if (x.id != y.id || x.target != y.target || x.can_activate != y.can_activate ||
            x.permanent_unlock != y.permanent_unlock || x.position.x != y.position.x ||
            x.position.y != y.position.y || x.position.z != y.position.z ||
            x.manual_puzzle != y.manual_puzzle || x.regions != y.regions) return false;
    }
    return true;
}
inline std::optional<std::int32_t> control_open_state(const Request &request) {
    std::optional<std::int32_t> result;
    for(const auto &capability:request.capabilities) {
        if(!usable_declaration(capability) || capability.runtime!="navigation")continue;
        std::optional<std::int32_t> state;
        if(capability.semantic=="binary_door" || capability.semantic=="binary_presence")state=1;
        else if(capability.semantic=="two_state_view") {
            const auto &p=capability.predicates;
            const int open=p.value("open_state",-1),closed=p.value("closed_state",-1);
            if(!p.value("geometry_state_binding_verified",false) || open<0 || open>1 ||
               closed<0 || closed>1 || open==closed || p.value("model","").empty() ||
               p.value("open_view","").empty() || p.value("closed_view","").empty() ||
               p.value("open_view","")==p.value("closed_view",""))return {};
            state=open;
        } else return {}; // No uniform opening-state command for this required behavior.
        if(result && result!=state)return {};
        result=state;
    }
    return result;
}
inline bool control_identity_matches(const Request &request,const Observation &o,std::uint64_t now) {
    if(!request.id || o.id!=request.id || !o.sampled_ms || now<o.sampled_ms ||
       now-o.sampled_ms>6000 || o.data_valid!=true || request.template_id.empty() ||
       o.actual_template!=request.template_id || !o.resolved_entity_id) return false;
    if(request.script_id)
        return authoring::script_key(request.script_id,request.slot_id)==request.id;
    return o.resolved_entity_id==request.id;
}
inline const ComponentObservation *control_component(const Observation &o,const Capability &capability,
                                                      std::uint64_t now) {
    const ComponentObservation *matched=nullptr;
    for(const auto &sample:o.components) if(sample.requested_component==capability.component) {
        if(matched || sample.component_found!=true || sample.component_type!=capability.component ||
           !sample.component_sampled_ms || now<sample.component_sampled_ms ||
           now-sample.component_sampled_ms>6000) return nullptr;
        matched=&sample;
    }
    if(matched)return matched;
    // Core observations use their already-checked entity freshness. A different
    // primary core cannot replace an unread secondary action component.
    return o.component_type==capability.component ? &o : nullptr;
}
inline std::optional<Observation> control_action_sample(const Request &request,const Observation &o,
                                                       std::uint64_t now) {
    if(!control_identity_matches(request,o,now))return {};
    const ComponentObservation *matched=nullptr;
    std::string component;
    for(const auto &capability:request.capabilities) {
        if(!needs_runtime(capability) || capability.semantic!="target_state_action")continue;
        const auto sample=control_component(o,capability,now);
        // A merged entity target list cannot attribute different action
        // components' commands. Keep that case unknown until per-action binding.
        if(!sample || (!component.empty() && component!=capability.component))return {};
        matched=sample;component=capability.component;
    }
    if(!matched)return {};
    Observation result=o;
    static_cast<ComponentObservation&>(result)=*matched;
    return result;
}
inline bool control_target_ready(const Request &request,const Observation &o,std::uint64_t now) {
    if(!control_identity_matches(request,o,now) || o.entity_loaded!=true ||
       o.entity_disabled!=false || o.entity_released!=false || o.server_destroyed==true ||
       o.root_locked_gameplay!=false || o.root_locked_progress!=false || o.info_locked_gameplay!=false ||
       o.server_is_locked==true || o.entity_is_locked==true ||
       !(o.progress_condition_present==false || o.progress_condition_passes==true))return false;
    bool found=false;
    for(const auto &capability:request.capabilities) {
        if(capability.runtime!="navigation")continue;
        if(!usable_declaration(capability))return false;
        const auto sample=control_component(o,capability,now);
        if(!sample || sample->logic_initialized!=true || sample->logic_started!=true ||
           sample->logic_released!=false || sample->logic_hidden!=false || sample->logic_paused!=false ||
           sample->logic_enabled==false || sample->has_electric_power==false)return false;
        if(capability.semantic=="two_state_view" &&
           (sample->door_model.empty() || capability.predicates.value("model","")!=sample->door_model))return false;
        found=true;
    }
    return found;
}
// A lift button is an independently locked access point, not an opening
// command for the lift. Its current CanInteract also depends on the lift's
// transient motion/floor, so it cannot stand in for persistent eligibility.
inline DeviceState classify_access(const Request &request,const Observation *observed,std::uint64_t now) {
    DeviceState state;state.id=request.id;state.evidence="lift-access-observation-unconfirmed";
    if(!observed || !control_identity_matches(request,*observed,now))return state;
    const Capability *access=nullptr;
    for(const auto &capability:request.capabilities) {
        if(capability.semantic!="lift_call_access" || !needs_runtime(capability))continue;
        if(access) {state.evidence="lift-access-component-ambiguous";return state;}
        access=&capability;
    }
    if(!access)return state;
    const auto component=control_component(*observed,*access,now);
    if(!component) {state.evidence="lift-access-component-unconfirmed";return state;}
    Observation sample=*observed;
    static_cast<ComponentObservation&>(sample)=*component;
    state.raw_state=sample.entity_is_locked?(*sample.entity_is_locked?1:0):-1;
    if(sample.entity_loaded!=true) {state.evidence="lift-access-not-loaded";return state;}
    if(sample.entity_is_locked==true || sample.server_is_locked==true ||
       sample.root_locked_gameplay==true || sample.root_locked_progress==true ||
       sample.root_original_locked==true || sample.root_completely_uninteractable==true ||
       sample.info_locked_gameplay==true || sample.progress_condition_passes==false ||
       sample.server_destroyed==true || sample.entity_disabled==true || sample.entity_released==true ||
       sample.logic_released==true || sample.logic_hidden==true || sample.logic_paused==true ||
       sample.logic_enabled==false || sample.has_electric_power==false) {
        state.availability=Availability::closed;state.evidence="lift-access-condition-locked";
        return state;
    }
    // The native button reads its own entity.properties[is_locked]. Missing
    // data must remain unknown even if the target lift's floors are available.
    const bool progress=sample.progress_condition_present==false ||
        (sample.progress_condition_present==true && sample.progress_condition_passes==true);
    if(sample.entity_is_locked!=false || !progress || !no_lock(sample)) {
        state.evidence="lift-access-prerequisites-unconfirmed";return state;
    }
    state.availability=Availability::open;state.evidence="lift-access-prerequisites-confirmed";
    // No can_activate/permanent_unlock: traversing this gate does not change
    // the lift's floor mask or promise any persistent world-state mutation.
    return state;
}
inline std::shared_ptr<const Snapshot> with_access_states(const Snapshot &base,const QueryPlan &plan,
    const std::vector<Observation> &observed,std::uint64_t now) {
    auto next=std::make_shared<Snapshot>(base);
    std::map<std::uint64_t,const Observation*> indexed;
    for(const auto &o:observed) {
        const auto [it,inserted]=indexed.emplace(o.id,&o);
        if(!inserted)it->second=nullptr; // Do not choose among conflicting identity samples.
    }
    for(const auto &[id,definition]:plan.definitions) {
        if(!has_semantic(definition.request.capabilities,"lift_call_access"))continue;
        auto collision=std::find_if(next->devices.begin(),next->devices.end(),
                                   [&](const auto &device){return device.id==id;});
        if(collision!=next->devices.end()) {
            // A single DeviceState id cannot independently represent a lift
            // and its own access gate. Never replace its floor mask with an
            // open button or borrow another navigation component's state.
            collision->availability=Availability::unknown;
            collision->can_activate=TriState::unknown;
            collision->permanent_unlock=false;
            collision->manual_puzzle=false;
            collision->evidence="lift-access-state-id-conflict";
            std::erase_if(next->controls,[&](const auto &control){return control.target==id;});
            continue;
        }
        const auto found=indexed.find(id);
        const bool scoped=base.scene==plan.scene && base.generation==plan.generation;
        next->devices.push_back(classify_access(definition.request,
            scoped && found!=indexed.end()?found->second:nullptr,now));
    }
    // with_effect_states is the final composition step and computes the
    // semantic revision once for navigation, supports, access and effects.
    return next;
}
inline bool manual_transport_locked(const Observation &sample,bool component=true) {
    return sample.entity_is_locked==true || sample.server_is_locked==true ||
       sample.root_locked_gameplay==true || sample.root_locked_progress==true ||
       sample.root_original_locked==true || sample.root_completely_uninteractable==true ||
       sample.info_locked_gameplay==true || sample.progress_condition_passes==false ||
       sample.server_destroyed==true || sample.entity_disabled==true || sample.entity_released==true ||
       (component && (sample.logic_released==true || sample.logic_hidden==true || sample.logic_enabled==false ||
       sample.has_electric_power==false));
}
inline std::optional<InteractionVector> manual_transport_body_offset(const std::vector<Observation> &rows,std::uint64_t now) {
    std::uint64_t latest=0;
    auto usable=[&](const InteractionSiteObservation &o) {
        if(!o.sampled_ms || now<o.sampled_ms || now-o.sampled_ms>500 || !o.nav_origin_verified ||
           o.player_sample_is_main_character!=true || !o.player_body_offset)return false;
        const auto d=*o.player_body_offset;
        return std::all_of(d.begin(),d.end(),[](float x){return std::isfinite(x);}) &&
            std::abs(d[0])<=.1f && std::abs(d[2])<=.1f && std::abs(d[1])<=4;
    };
    for(const auto &row:rows)if(usable(row.interaction))latest=std::max(latest,row.interaction.sampled_ms);
    std::optional<InteractionVector> result;
    for(const auto &row:rows)if(usable(row.interaction) && latest-row.interaction.sampled_ms<=100) {
        const auto delta=*row.interaction.player_body_offset;
        if(result)for(int i=0;i<3;++i)if(std::abs((*result)[i]-delta[i])>.01f)return {};
        result=delta;
    }
    return result;
}
// Each direction is a separate local operation. This never turns a button
// state, current platform pose, or observed proximity into a completed action.
inline std::shared_ptr<const Snapshot> with_manual_transport_states(const Snapshot &base,const QueryPlan &plan,
    const std::vector<Observation> &observed,std::uint64_t now) {
    auto next=std::make_shared<Snapshot>(base);
    std::map<std::uint64_t,const Observation*> indexed;
    for(const auto &o:observed)if(!indexed.emplace(o.id,&o).second)indexed[o.id]=nullptr;
    const auto body_offset=manual_transport_body_offset(observed,now);
    std::set<std::uint64_t> duplicate_operations,seen;
    for(const auto &entry:plan.manual_transports)if(!seen.insert(entry.access.operation_id).second)
        duplicate_operations.insert(entry.access.operation_id);
    for(const auto &entry:plan.manual_transports) {
        const auto &access=entry.access;
        auto collision=std::find_if(next->devices.begin(),next->devices.end(),[&](const auto &d){return d.id==access.operation_id;});
        if(collision!=next->devices.end()) {
            collision->availability=Availability::unknown;collision->can_activate=TriState::unknown;
            collision->permanent_unlock=false;collision->manual_puzzle=false;
            collision->evidence="manual-transport-operation-identity-conflict";
            std::erase_if(next->controls,[&](const auto &c){return c.target==access.operation_id;});continue;
        }
        DeviceState state;state.id=access.operation_id;state.manual_puzzle=true;
        state.manual_action="call-and-ride-platform";state.evidence="manual-transport-prerequisites-unconfirmed";
        const auto device=plan.definitions.find(entry.platform),button=plan.definitions.find(access.id);
        const auto po=indexed.find(entry.platform),bo=indexed.find(access.id);
        const Observation *platform=po==indexed.end()?nullptr:po->second,*source=bo==indexed.end()?nullptr:bo->second;
        bool declared=base.scene==plan.scene && base.generation==plan.generation &&
            !duplicate_operations.contains(access.operation_id) && access.conditional &&
            !access.binding.empty() && !access.source.empty() && !access.operation_component.empty() &&
            entry.from_state>=0 && entry.to_state>=0 && entry.from_state!=entry.to_state &&
            access.operation_id==assets::manual_transport_operation_id(entry.platform,access.id,entry.from_state,entry.to_state) &&
            device!=plan.definitions.end() && button!=plan.definitions.end();
        std::optional<Observation> action,platform_component;
        bool platform_identity=false,source_identity=false;
        if(declared) {
            const auto &r=button->second.request;
            declared=r.script_id==access.script_id && r.slot_id==access.slot_id && r.script_id &&
                authoring::script_key(r.script_id,r.slot_id)==r.id;
            declared=declared && std::count_if(r.capabilities.begin(),r.capabilities.end(),[&](const auto &cap) {
                return usable_declaration(cap) && cap.semantic=="target_state_action" && cap.component==access.operation_component;
            })==1;
            platform_identity=platform && control_identity_matches(device->second.request,*platform,now);
            source_identity=source && control_identity_matches(r,*source,now);
            if(source_identity)action=control_action_sample(r,*source,now);
            if(action && action->component_type!=access.operation_component)action.reset();
        }
        if(declared) {
            bool bound=false;
            for(const auto &cap:device->second.request.capabilities)if(usable_declaration(cap) && cap.semantic=="callable_waypoints") {
                if(platform_identity)if(const auto actual=control_component(*platform,cap,now)) {
                    platform_component=*platform;static_cast<ComponentObservation&>(*platform_component)=*actual;
                }
                const auto binding=cap.predicates.value("manual_transport_binding",assets::Json::object());
                const auto indices=binding.value("state_indices",std::vector<int>{});
                bound=binding.value("platform",std::uint64_t{})==entry.platform &&
                    binding.value("script_id",std::uint64_t{})==access.script_id &&
                    binding.value("authority","")=="configuration-association" &&
                    indices.size()==2 && access.from>=0 && access.from<2 && access.to>=0 && access.to<2 &&
                    indices[access.from]==entry.from_state && indices[access.to]==entry.to_state;
            }
            declared=bound;
        }
        if(declared) {
            bool trigger_locked=false;
            unsigned active_sites=0;bool every_active_site_failed=true;
            if(source_identity && action && source->interaction.sampled_ms && now>=source->interaction.sampled_ms && now-source->interaction.sampled_ms<=6000)
                for(const auto &site:source->interaction.candidates)
                    if(site.action_bound_to_core && site.action_owner==access.operation_component &&
                       site.trigger_enabled==true && site.component_enabled==true &&
                       site.sampled_ms && now>=site.sampled_ms && now-site.sampled_ms<=6000) {
                        ++active_sites;
                        every_active_site_failed&=site.locked==true || site.condition_failed==true;
                    }
            // Disabled options (often the alternate current-state action) and
            // unknown candidates cannot establish a known lock. A viable
            // enabled alternative must not be masked by a failed sibling.
            trigger_locked=active_sites>0 && every_active_site_failed;
            const bool locked=(platform_identity && manual_transport_locked(*platform,false)) ||
                (platform_component && manual_transport_locked(*platform_component)) ||
                (source_identity && manual_transport_locked(*source,false)) ||
                (action && (manual_transport_locked(*action) || action->switch_once==true ||
                            action->switch_requires_submission==true || action->switch_timed==true)) || trigger_locked;
            if(locked) {
                state.availability=Availability::blocked;state.can_activate=TriState::no;
                state.evidence="manual-transport-prerequisite-locked";
            } else if(platform_identity && action && no_lock(*action) &&
                      classify(device->second,*platform,now).availability==Availability::open) {
                state.availability=Availability::closed;state.can_activate=TriState::yes;
                state.evidence="manual-transport-authored-shore-operation";
            }
        }
        next->devices.push_back(state);
        if(!declared)continue;
        Control control;control.id=access.id;control.target=access.operation_id;
        control.position={access.position.x,access.position.y,access.position.z};
        control.manual_puzzle=true;control.can_activate=state.can_activate;control.evidence="manual-transport-authored-shore-operation";
        // A live bound action can improve the authored approach witness. If it
        // is out of range, retain eligibility; CanInteract is distance-sensitive.
        std::set<std::string> methods;
        if(source_identity)for(const auto &site:source->interaction.candidates)
            if(site.action_owner==access.operation_component && site.action_bound_to_core && !site.action_method.empty())
                methods.insert(site.action_method);
        if(source_identity && methods.size()==1 && body_offset && source->interaction.player_body_offset &&
           source->interaction.sampled_ms<=now && now-source->interaction.sampled_ms<=500 &&
           *source->interaction.player_body_offset==*body_offset)
            control.regions=interaction_regions(source->interaction,now,*methods.begin(),access.operation_component);
        if(control.regions.empty()) {
            const auto &shape=access.operation_region;
            if(body_offset &&
               shape.is_object() && shape.value("shape","")=="sphere" && shape.value("space","")=="world-player-body" &&
               shape.value("source","")=="authored-trigger-observer" && shape.value("direction_checks",true)==false &&
               shape.contains("center") && shape.contains("radius")) {
                const auto delta=*body_offset;
                const auto center=shape.at("center").get<InteractionVector>();
                const auto radius=shape.at("radius").get<float>();
                if(std::all_of(delta.begin(),delta.end(),[](float x){return std::isfinite(x);}) &&
                   std::all_of(center.begin(),center.end(),[](float x){return std::isfinite(x);}) &&
                   std::abs(delta[0])<=.1f && std::abs(delta[2])<=.1f && std::abs(delta[1])<=4 &&
                   std::isfinite(radius) && radius>0 && radius<=5) {
                    InteractionRegion region;region.sphere=true;region.radius=radius;region.center=center;
                    region.center[0]-=delta[0];region.center[2]-=delta[2];region.body_offset=delta[1];
                    region.identity="manual-authored-operation:"+std::to_string(access.operation_id);
                    control.regions.push_back(std::move(region));
                }
            }
        }
        if(control.regions.empty() && state.can_activate!=TriState::no) {
            control.can_activate=TriState::unknown;control.evidence="manual-operation-body-origin-unconfirmed";
            next->devices.back().availability=Availability::unknown;
            next->devices.back().can_activate=TriState::unknown;
            next->devices.back().evidence=control.evidence;
        }
        next->controls.push_back(std::move(control));
    }
    return next; // Final effect composition owns semantic revision calculation.
}
inline std::shared_ptr<const Snapshot> interpret(const QueryPlan &plan,
    const std::vector<Observation> &observations, std::uint64_t now, const Snapshot *previous = nullptr) {
    auto next = std::make_shared<Snapshot>();
    next->scene = plan.scene; next->generation = plan.generation; next->received_ms = now;
    for (std::size_t i = 0; i < plan.requests.size(); ++i) {
        const auto &d = plan.definitions.at(plan.requests[i].id);
        DeviceState state; state.id = d.request.id;
        if (i < observations.size()) state = classify(d, observations[i], now);
        next->devices.push_back(state);
        // Only capabilities with a proved self-operation relation may expose a
        // self control. Operation-region validation is a separate planner step.
        const bool self_control=std::any_of(d.request.capabilities.begin(),d.request.capabilities.end(),
            [](const auto &c){return usable_declaration(c) && c.semantic=="binary_presence" &&
                                   c.predicates.value("self_control",false);});
        if(state.permanent_unlock && self_control)
            next->controls.push_back({d.request.id,d.request.id,d.position,state.can_activate,true});
    }
    auto controls = plan.door_controls;
    auto fresh_identity = [&](std::size_t i) {
        if (i >= observations.size()) return false;
        const auto &o = observations[i];
        const auto &r = plan.requests[i];
        return control_identity_matches(r,o,now);
    };
    for (std::size_t a = 0; a < plan.requests.size(); ++a) {
        if (!has_semantic(plan.requests[a].capabilities,"target_state_action") || !fresh_identity(a)) continue;
        const auto &o = observations[a];
        if (!o.control_targets || o.control_targets_conflict) continue;
        if(!control_action_sample(plan.requests[a],o,now))continue;
        for (auto actual_target : *o.control_targets)
            for (std::size_t b = 0; b < plan.requests.size(); ++b) {
                const auto &r = plan.requests[b];
                if(!has_behavior(r.capabilities,"gate") && !has_semantic(r.capabilities,"two_state_view") &&
                   !has_semantic(r.capabilities,"binary_presence"))continue;
                auto resolved = r.script_id ? (fresh_identity(b) ? observations[b].resolved_entity_id : 0) : r.id;
                if (resolved && resolved == actual_target) controls.emplace_back(o.id, r.id);
            }
    }
    std::sort(controls.begin(), controls.end());
    controls.erase(std::unique(controls.begin(), controls.end()), controls.end());
    for (auto [source, target] : controls) {
        auto index = [&](std::uint64_t id) {
            return std::size_t(std::find_if(plan.requests.begin(), plan.requests.end(),
                                            [&](const auto &r) { return r.id == id; }) -
                               plan.requests.begin());
        };
        auto a = index(source), b = index(target);
        if (a >= next->devices.size() || b >= next->devices.size())
            continue;
        const auto &from = next->devices[a], &to = next->devices[b];
        // An authored switch->door link is a planned opening action. Reaching
        // its actual position is checked by the planner; it does not mark the
        // physical door open. No successful offline-server interaction is needed.
        Control c{source, target, plan.definitions.at(source).position, TriState::unknown, false};
        const auto action=a<observations.size()?control_action_sample(plan.requests[a],observations[a],now):std::nullopt;
        const bool prerequisites=action && no_lock(*action) && b<observations.size() &&
            control_target_ready(plan.requests[b],observations[b],now);
        if(prerequisites)c.can_activate=TriState::yes;
        const auto opening_state=control_open_state(plan.definitions.at(target).request);
        c.evidence = "authored-door-control-reachable";
        if (std::find(plan.door_controls.begin(), plan.door_controls.end(), std::pair{source, target}) == plan.door_controls.end())
            c.evidence = "client-blackboard-control-reachable";
        if (!has_behavior(plan.definitions.at(target).request.capabilities,"gate") &&
            !has_semantic(plan.definitions.at(target).request.capabilities,"two_state_view")) {
            c.can_activate = prerequisites && to.permanent_unlock ? TriState::yes : TriState::unknown;
            c.evidence = "authored-device-control";
        }
        if(!prerequisites)c.evidence="control-prerequisites-or-identity-unconfirmed";
        if(!opening_state) {
            c.can_activate=TriState::unknown;
            c.evidence="control-opening-state-unproved";
        }
        if (auto condition = plan.control_conditions.find({source, target}); condition != plan.control_conditions.end()) {
            for (const auto &[key, property] : condition->second.items()) {
                if (property.value("conflict", false)) {
                    c.can_activate = TriState::unknown;
                    c.evidence = "control-config-conflict";
                    continue;
                }
                const auto values = property.value("values", assets::Json::array());
                if (values.size() != 1) continue;
                auto bits = values[0].value("bits", std::uint64_t{});
                auto type = property.value("type", 0u);
                if ((key == "target_state" && (type != 3 || !opening_state || bits != std::uint64_t(*opening_state))) ||
                    (key == "use_count_down" && (type == 1 || type == 2) && bits != 0) ||
                    (key == "submit_id" && (type == 7 || type == 8) &&
                     (!values[0].contains("text") || !values[0]["text"].is_string() || values[0]["text"] != ""))) {
                    c.can_activate = TriState::unknown;
                    c.evidence = "control-special-command";
                }
            }
        }
        if (from.can_activate == TriState::no || to.can_activate == TriState::no ||
            from.availability == Availability::blocked || to.availability == Availability::blocked) {
            c.can_activate = TriState::no;
            c.evidence = "door-control-condition-locked";
        }
        for (auto i : {a, b}) {
            if (c.can_activate == TriState::no || i >= observations.size()) continue;
            const auto &o = i==a && action ? *action : observations[i];
            const auto &d = plan.definitions.at(plan.requests[i].id);
            if (!control_identity_matches(d.request,o,now)) {
                c.can_activate=TriState::unknown;
                c.evidence="door-control-identity-or-freshness-unconfirmed";
                continue;
            }
            if (!o.actual_template.empty() && o.actual_template != d.request.template_id) {
                c.can_activate = TriState::unknown;
                c.evidence = "door-control-identity-mismatch";
                break;
            }
            if (o.server_destroyed == true || o.entity_disabled == true ||
                o.root_locked_gameplay == true || o.root_locked_progress == true ||
                o.info_locked_gameplay == true || o.server_is_locked == true || o.entity_is_locked == true ||
                o.progress_condition_passes == false ||
                (i == a && (o.root_original_locked == true || o.root_completely_uninteractable == true ||
                            o.has_electric_power == false || o.logic_enabled == false))) {
                c.can_activate = TriState::no;
                c.evidence = "door-control-condition-locked";
                break;
            }
            if (i != a) continue;
            if (o.control_targets_conflict) {
                c.can_activate = TriState::unknown;
                c.evidence = "control-runtime-reference-conflict";
            } else if (o.control_targets) {
                const auto &r = plan.requests[b];
                auto resolved = r.script_id ? (fresh_identity(b) ? observations[b].resolved_entity_id : 0) : r.id;
                if (!resolved || std::find(o.control_targets->begin(), o.control_targets->end(), resolved) == o.control_targets->end()) {
                    c.can_activate = TriState::unknown;
                    c.evidence = "control-runtime-target-changed";
                }
            }
            // Explicit special requirements are not ordinary open-door buttons.
            if (o.switch_requires_submission == true) {
                c.can_activate = TriState::unknown;
                c.evidence = "door-control-submission-unconfirmed";
            }
            if (o.switch_timed == true) {
                c.can_activate = TriState::unknown;
                c.evidence = "door-control-timing-unconfirmed";
            }
            if (o.switch_target_state && (!opening_state || *o.switch_target_state != *opening_state)) {
                c.can_activate = TriState::unknown;
                c.evidence = "door-control-non-opening-command";
            }
        }
        c.permanent_unlock = c.can_activate == TriState::yes;
        next->controls.push_back(c);
    }
    next->revision = previous ? previous->revision + !same_semantics(*previous, *next) : 1;
    return next;
}
} // namespace endfield_map::mechanisms
