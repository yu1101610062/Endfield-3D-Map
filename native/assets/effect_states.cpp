#include "effect_states.hpp"
#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <set>

namespace endfield_map::assets {
namespace {
// Gameplay's MemoryPack wrappers order fields alphabetically within each
// declaring class, base before derived. These are serialized field counts,
// not offsets in a managed object. ConditionValue is an unmanaged 16-byte
// struct; strings reference the installation's own indexed string pool.
struct Decoder {
    Cursor r;
    const std::function<std::string(unsigned)> &lookup;
    size_t objects = 0;
    bool boolean() {
        auto v = r.get<std::uint8_t>();
        require(v <= 1, "Invalid MVSC Boolean");
        return v != 0;
    }
    int integer() { return r.get<std::int32_t>(); }
    float number() {
        auto v = r.get<float>();
        require(std::isfinite(v), "Nonfinite MVSC number");
        return v;
    }
    Json string() {
        auto i = r.get<unsigned>();
        if (i == 0xffffffffu || i == 0xfffffffeu) return nullptr;
        auto s = lookup(i);
        require(s.size() <= 4096, "Oversized MVSC string");
        return s;
    }
    void object(unsigned fields) {
        require(++objects <= 20000 && r.get<std::uint8_t>() == fields,
                "Unsupported MVSC object layout");
    }
    template<class F> Json array(F item, unsigned maximum = 4096) {
        auto n = integer();
        require(n >= -1 && (n < 0 || unsigned(n) <= maximum), "Oversized MVSC collection");
        if (n == -1) return nullptr;
        Json a = Json::array();
        for (int i = 0; i < n; ++i) a.push_back(item());
        return a;
    }
    Json curve() {
        require(r.get<std::uint8_t>() == 255, "MVSC curve interpolation is unsupported");
        return nullptr;
    }
    Json behavior() {
        const auto tag = r.get<std::uint8_t>();
        unsigned fields = 0;
        switch (tag) {
        case 18: fields = 8; break; // SetActive
        case 14: fields = 8; break; // MovableSurface (GameObject activation + nav transform refresh)
        case 8: fields = 16; break; // DitherTransparent
        case 13: fields = 15; break; // InkWashAdjust
        case 10: fields = 17; break; // Effect
        case 1: fields = 14; break; // Audio
        case 0: fields = 15; break; // AINavMeshCtrl
        case 12: fields = 11; break; // Emissive
        case 4: fields = 12; break; // AudioSpatialAudio
        default: throw std::runtime_error("Unsupported MVSC behavior union");
        }
        object(fields);
        Json j;
        j["canLoopActive"] = boolean();
        j["needForceExecute"] = boolean();
        j["normalizedTimeFlowBasedActive"] = boolean();
        j["time"] = number();
        j["timeFlowSwitch"] = integer();
        const int type = integer(); j["type"] = type;
        if (tag == 18) {
            require(type == 3, "MVSC SetActive union/type conflict");
            j["kind"] = "set_active";
            j["active"] = boolean(); j["gameObjName"] = string();
        } else if (tag == 14) {
            require(type == 17, "MVSC movable surface union/type conflict");
            j["kind"] = "movable_surface";
            j["active"] = boolean(); j["gameObjName"] = string();
        } else if (tag == 8) {
            require(type == 11, "MVSC dither union/type conflict");
            j["kind"] = "visual";
            j["alpha"] = number(); j["alphaDependBlackBoard"] = boolean();
            j["alphaDependFloatKey"] = string(); j["duration"] = number();
            j["durationDependBlackBoard"] = boolean(); j["durationDependFloatKey"] = string();
            j["ease"] = integer(); j["nodeName"] = string();
            j["setStartAlpha"] = boolean(); j["startAlpha"] = number();
        } else if (tag == 13) {
            require(type == 19, "MVSC ink-wash union/type conflict");
            j["kind"] = "visual";
            j["active"] = boolean(); j["ctrlType"] = integer(); j["dependFloatKey"] = string();
            j["duration"] = number(); j["easeType"] = integer(); j["fromVal"] = number();
            j["lockState"] = boolean(); j["nodeName"] = string(); j["toVal"] = number();
        } else if (tag == 10) {
            require(type == 0, "MVSC effect union/type conflict");
            j["kind"] = "visual";
            j["active"] = boolean(); j["dontFollowTrans"] = boolean();
            j["effectAnimationState"] = integer(); j["effectId"] = string();
            j["effectNodeName"] = string(); j["fireAndForget"] = boolean();
            j["followRot"] = boolean(); j["force"] = boolean(); j["innerId"] = integer();
            j["isLoadImmediately"] = boolean(); j["isPersistence"] = boolean();
        } else if(tag==0) {
            require(type==12,"MVSC navigation obstacle union/type conflict");
            j["kind"]="navigation_obstacle";
            j["ctrlType"]=integer();j["height"]=number();j["innerId"]=r.get<unsigned>();
            auto vector=[&] {return Json::array({number(),number(),number()});};
            j["localCenter"]=vector();j["localRotation"]=vector();
            j["obstacleShape"]=integer();j["obstacleType"]=integer();j["radius"]=number();j["size"]=vector();
        } else if(tag==12) {
            require(type==2,"MVSC emissive union/type conflict");j["kind"]="visual";
            j["blendTime"]=number();j["emissiveConfigHash"]=r.get<std::uint64_t>();
            j["emissiveNodeName"]=string();j["isBlend"]=boolean();j["isColorBlend"]=boolean();
        } else if(tag==4) {
            require(type==13,"MVSC spatial audio union/type conflict");j["kind"]="audio";
            j["continuous"]=boolean();j["dependBlackBoard"]=boolean();j["dependFloatKey"]=string();
            j["directSet"]=boolean();j["targetClosePercentage"]=number();j["totalTime"]=number();
        } else {
            require(type == 1, "MVSC audio union/type conflict");
            j["kind"] = "audio";
            j["audioNodeName"] = string(); j["customAudioId"] = string();
            j["eAudioTriggerState"] = integer(); j["isCustom"] = boolean();
            j["isDirectlyPlay"] = boolean(); j["normalAudioId"] = integer();
            j["stopOnEnd"] = boolean(); j["transitionTime"] = number();
        }
        return j;
    }
    Json condition() {
        object(4); Json j;
        j["comparison"] = integer();
        Json v; v["boolValue"] = boolean(); r.skip(3);
        v["floatValue"] = number(); v["intValue"] = integer(); v["type"] = integer();
        j["conditionValue"] = std::move(v);
        j["isInvert"] = boolean(); j["key"] = string(); return j;
    }
    Json setting() {
        object(11); Json j;
        j["blendCurve"] = curve(); j["blendDuration"] = number(); j["blendInCurve"] = curve();
        j["blendMode"] = integer(); j["blendOutCurve"] = curve();
        j["doNotInheritSameAnimationTime"] = boolean(); j["easeType"] = integer();
        j["exitTime"] = number(); j["hasExitTime"] = boolean();
        j["isFixedDuration"] = boolean(); j["offset"] = number(); return j;
    }
    Json transition() {
        object(4); object(2); Json j, group;
        group["conditions"] = array([&] { return condition(); }); group["logic"] = integer();
        j["conditionGroup"] = std::move(group); j["priority"] = integer();
        j["targetStateName"] = string(); j["transitionSetting"] = setting(); return j;
    }
    Json clip() {
        object(13); Json j;
        j["animationClipName"] = string(); j["blendInDuration"] = number();
        j["blendOutDuration"] = number(); j["clipIn"] = number();
        j["easeInDuration"] = number(); j["easeOutDuration"] = number(); j["endTime"] = number();
        j["mixInCurve"] = curve(); j["mixOutCurve"] = curve();
        j["postExtrapolation"] = integer(); j["preExtrapolation"] = integer();
        j["speed"] = number(); j["startTime"] = number(); return j;
    }
    Json state() {
        object(20); Json j;
        j["allowSleep"] = boolean(); j["animationClipName"] = string(); j["basedParamKey"] = string();
        j["behaviors"] = array([&] { return behavior(); });
        j["clipSegments"] = array([&] { return clip(); });
        for (const auto *k : {"isComplexAnimation", "isEmpty", "isHaveClip", "isLoop",
                             "isSpeedBasedByParam", "isStartingNode", "isSyncedWithGlobalTime",
                             "isSyncedWithRenderTime"}) j[k] = boolean();
        j["smoothTime"] = number(); j["speed"] = number(); j["speedBasedParamKey"] = string();
        j["stateName"] = string(); j["stateType"] = integer(); j["totalTime"] = number();
        j["transitions"] = array([&] { return transition(); }); return j;
    }
    Json layer() {
        object(5); Json j;
        j["hasAnimClip"] = boolean(); j["index"] = integer(); j["layerName"] = string();
        j["stateDatas"] = array([&] { return state(); }, 256); j["weight"] = number(); return j;
    }
    Json animator() {
        object(2); Json j; j["layerFsmDatas"] = array([&] { return layer(); }, 32);
        j["modelName"] = string(); return j;
    }
    Json model() {
        object(7); Json j;
        j["cameraSignalSourceAssetHashes"] = array([&] { return Json(r.get<std::uint64_t>()); });
        j["clipAssetInfos"] = array([&] {
            object(2); Json c; c["animationClipHash"] = r.get<std::uint64_t>();
            c["animationClipName"] = string(); return c;
        });
        j["effectIds"] = array([&] { return string(); });
        j["emissiveConfigHashes"] = array([&] { return Json(r.get<std::uint64_t>()); });
        j["modelAnimatorDatas"] = array([&] { return animator(); }, 32);
        j["modelId"] = string(); j["preTickAnimator"] = boolean();
        require(r.pos == r.data.size(), "Trailing MVSC data"); return j;
    }
};
// -1 unknown, 0 false, 1 true. Missing facts cannot silently become zero.
int test_condition(const Json &c, const Json &facts) {
    if (!c.at("key").is_string()) return -1;
    const auto key = c.at("key").get<std::string>();
    if (!facts.contains(key)) return -1;
    const auto &a = facts.at(key), &v = c.at("conditionValue");
    const int type = v.at("type"), op = c.at("comparison");
    bool match = false;
    if (type == 0 || type == 3) {
        if (!a.is_boolean() || op != 0) return -1;
        match = a.get<bool>() == v.at("boolValue").get<bool>();
    } else if (type == 1 || type == 2) {
        if (!a.is_number() || (type == 2 && !a.is_number_integer())) return -1;
        const double x = a.get<double>(), y = v.at(type == 1 ? "floatValue" : "intValue").get<double>();
        if (!std::isfinite(x) || !std::isfinite(y)) return -1;
        switch (op) {
        case 0: match = x == y; break;
        case 1: match = x > y; break;
        case 2: match = x < y; break;
        case 3: match = x >= y; break;
        case 4: match = x <= y; break;
        default: return -1;
        }
    } else return -1;
    return match != c.at("isInvert").get<bool>();
}
int test_group(const Json &g, const Json &facts) {
    const int logic = g.at("logic");
    if (logic != 0 && logic != 1) return -1;
    const auto &conditions = g.at("conditions");
    if (!conditions.is_array()) return -1;
    bool unknown = false;
    for (const auto &c : conditions) {
        const int v = test_condition(c, facts);
        if ((logic == 0 && v == 0) || (logic == 1 && v == 1)) return v;
        unknown |= v == -1;
    }
    return unknown ? -1 : logic == 0;
}
} // namespace

Json parse_effect_states(View bytes, const std::function<std::string(unsigned)> &lookup) {
    require(bytes.size() <= 8 * 1024 * 1024 && bool(lookup), "Invalid MVSC input");
    return Decoder{Cursor(bytes), lookup}.model();
}

bool effect_current_state_immediate(const Json &model, const Json &facts) {
    try {
        if(!resolve_effect_shapes(model,facts).value("verified",false))return false;
        for(const auto &animator:model.at("modelAnimatorDatas"))
            for(const auto &layer:animator.at("layerFsmDatas")) {
                if(layer.at("hasAnimClip")!=false)return false;
                std::map<std::string,const Json *> states;
                std::deque<std::string> pending;
                for(const auto &state:layer.at("stateDatas")) {
                    states.emplace(state.at("stateName").get<std::string>(),&state);
                    if(state.at("isStartingNode")==true)pending.push_back(state.at("stateName").get<std::string>());
                }
                std::set<std::string> visited;
                while(!pending.empty()) {
                    auto name=std::move(pending.front());pending.pop_front();
                    if(!visited.insert(name).second)continue;
                    const auto &state=*states.at(name);
                    if(state.at("isHaveClip")!=false || state.at("isComplexAnimation")!=false)return false;
                    for(const auto &behavior:state.at("behaviors")) {
                        const auto kind=behavior.at("kind").get<std::string>();
                        if(kind=="audio" || kind=="visual")continue;
                        if(behavior.at("time").get<double>()!=0 || behavior.at("normalizedTimeFlowBasedActive")!=false)
                            return false;
                    }
                    int priority=std::numeric_limits<int>::min();
                    for(const auto &transition:state.at("transitions"))
                        if(test_group(transition.at("conditionGroup"),facts)==1)
                            priority=std::max(priority,transition.at("priority").get<int>());
                    for(const auto &transition:state.at("transitions")) {
                        if(transition.at("priority").get<int>()!=priority ||
                           test_group(transition.at("conditionGroup"),facts)!=1)continue;
                        const auto &setting=transition.at("transitionSetting");
                        if(setting.at("hasExitTime")!=false || setting.at("blendDuration").get<double>()!=0)return false;
                        pending.push_back(transition.at("targetStateName").get<std::string>());
                    }
                }
            }
        return true;
    } catch(const std::exception &) {return false;}
}

std::vector<int> effect_integer_state_candidates(const Json &model, const std::string &key) {
    require(!key.empty(), "Missing projected state key");
    std::set<int> values;
    for (const auto &animator : model.at("modelAnimatorDatas"))
        for (const auto &layer : animator.at("layerFsmDatas"))
            for (const auto &state : layer.at("stateDatas"))
                for (const auto &transition : state.at("transitions"))
                    for (const auto &condition : transition.at("conditionGroup").at("conditions")) {
                        if (condition.at("key") != key) continue;
                        const auto &value = condition.at("conditionValue");
                        require(value.at("type") == 2 && value.at("intValue").is_number_integer(),
                                "Projected model state is not an integer");
                        values.insert(value.at("intValue").get<int>());
                        require(values.size() <= 64, "Too many projected model states");
                    }
    return {values.begin(), values.end()};
}

Json resolve_effect_shapes(const Json &model, const Json &facts) {
    Json out{{"verified", false}, {"reason", "unsupported-model-state"}, {"shapes", Json::array()}};
    auto fail = [&](const char *reason) { out["reason"] = reason; out["shapes"] = Json::array(); return out; };
    try {
        const auto &animators = model.at("modelAnimatorDatas");
        if (!facts.is_object() || !animators.is_array() || animators.size() != 1)
            return fail("multiple-or-missing-model-animators");
        // SetActive node paths are relative to this animator's model, not
        // necessarily to the prefab root. Until child-model binding is
        // resolved, accepting those paths could activate an unrelated surface
        // with the same name elsewhere in the prefab.
        if (animators.at(0).value("modelName", "") != "$$ROOT$$")
            return fail("model-animator-scope-unconfirmed");
        const auto &layers = animators.at(0).at("layerFsmDatas");
        if (!layers.is_array() || layers.size() != 1) return fail("multiple-or-missing-state-layers");
        const auto &layer = layers.at(0);
        if (layer.at("hasAnimClip") == true || layer.at("weight").get<double>() != 1.0)
            return fail("animated-or-blended-layer");
        std::map<std::string, const Json *> states;
        std::string start;
        for (const auto &s : layer.at("stateDatas")) {
            const auto name = s.at("stateName").get<std::string>();
            if (name.empty() || !states.emplace(name, &s).second) return fail("ambiguous-state-name");
            if (s.at("isStartingNode") == true) {
                if (!start.empty()) return fail("multiple-starting-states");
                start = name;
            }
        }
        if (start.empty() || states.size() > 256) return fail("missing-or-oversized-state-graph");
        struct Work { std::string state; Json active, surfaces; };
        std::deque<Work> pending{{start, Json::object(), Json::object()}};
        std::set<std::string> visited, emitted;
        while (!pending.empty()) {
            Work w = std::move(pending.front()); pending.pop_front();
            if (!states.contains(w.state)) return fail("missing-transition-target");
            const auto &s = *states.at(w.state);
            if (s.at("isHaveClip") == true || s.at("isComplexAnimation") == true ||
                s.at("stateType").get<int>() != 0 ||
                (s.at("clipSegments").is_array() && !s.at("clipSegments").empty()))
                return fail("state-requires-geometry-animation");
            if (!s.at("behaviors").is_array()) return fail("missing-behavior-list");
            // Each work item owns its shape. Changes along this one sequence
            // persist, while changes from another possible phase do not leak in.
            std::map<std::string, std::pair<double, bool>> switches;
            for (const auto &b : s.at("behaviors")) {
                const auto kind = b.at("kind").get<std::string>();
                if (kind == "audio" || kind == "visual") continue;
                if ((kind != "set_active" && kind != "movable_surface") ||
                    b.at("normalizedTimeFlowBasedActive") == true)
                    return fail("unsupported-spatial-behavior");
                if (s.value("isLoop", false)) return fail("looping-spatial-state");
                const auto node = b.at("gameObjName").get<std::string>();
                const double time = b.at("time"); const bool active = b.at("active");
                if (node.empty() || time < 0 || !std::isfinite(time)) return fail("invalid-node-activation");
                // AIMovableSurfaceBehavior uses GameObject.SetActive too;
                // its extra operation is RefreshNavmeshTransform on enable.
                auto it = switches.find(node);
                if (it != switches.end() && it->second.first == time && it->second.second != active)
                    return fail("conflicting-node-activation");
                if (it == switches.end() || it->second.first <= time) switches[node] = {time, active};
                if (kind == "movable_surface") w.surfaces[node] = active;
            }
            for (const auto &[node, change] : switches) w.active[node] = change.second;
            const auto identity = w.state + '\n' + w.active.dump() + '\n' + w.surfaces.dump();
            if (!visited.insert(identity).second) continue;
            if (visited.size() > 1024) return fail("state-search-limit");
            int priority = std::numeric_limits<int>::min();
            int unknown_priority = std::numeric_limits<int>::min();
            std::vector<const Json *> choices;
            if (!s.at("transitions").is_array()) return fail("missing-transition-list");
            for (const auto &t : s.at("transitions")) {
                const int truth = test_group(t.at("conditionGroup"), facts), p = t.at("priority");
                if (truth == -1) unknown_priority = std::max(unknown_priority, p);
                if (truth != 1) continue;
                if (p > priority) { priority = p; choices.clear(); }
                if (p == priority) choices.push_back(&t);
            }
            if (unknown_priority != std::numeric_limits<int>::min() && unknown_priority >= priority)
                return fail("transition-fact-unconfirmed");
            if (!choices.empty() && std::any_of(switches.begin(), switches.end(),
                    [](const auto &change) { return change.second.first > 0; }))
                return fail("timed-activation-before-transition-unconfirmed");
            if (choices.empty()) {
                const auto key = w.active.dump() + '\n' + w.surfaces.dump();
                if (w.active.empty() && w.surfaces.empty()) return fail("no-authored-shape-activation");
                if (emitted.insert(key).second)
                    out["shapes"].push_back({{"state", w.state}, {"active_nodes", w.active},
                                             {"movable_surfaces", w.surfaces}});
                continue;
            }
            for (const auto *t : choices)
                pending.push_back({t->at("targetStateName").get<std::string>(), w.active, w.surfaces});
        }
        if (out["shapes"].empty()) return fail("no-stable-state-under-facts");
        out["verified"] = true; out["reason"] = "authored-static-state-projection";
        return out;
    } catch (const std::exception &) { return fail("invalid-state-graph"); }
}

Json resolve_gate_projection(const Json &model,const Json &closed_facts,const Json &open_facts) {
    Json result={{"verified",false},{"reason","unverified-navigation-obstacle-binding"}};
    try {
        const auto &animators=model.at("modelAnimatorDatas");
        require(animators.is_array() && animators.size()==1 && animators[0].at("modelName")=="$$ROOT$$",
                "Gate model scope is ambiguous");
        const auto &layers=animators[0].at("layerFsmDatas");
        require(layers.is_array() && layers.size()==1,"Gate has multiple animation layers");
        std::map<std::string,const Json *> states;
        std::string initial;
        for(const auto &state:layers[0].at("stateDatas")) {
            const auto name=state.at("stateName").get<std::string>();
            require(!name.empty() && states.emplace(name,&state).second,"Duplicate gate state");
            if(state.at("isStartingNode").get<bool>()) {
                require(initial.empty(),"Multiple gate start states");initial=name;
            }
        }
        require(!initial.empty(),"Gate has no initial state");
        auto project=[&](const Json &facts) {
            std::string current=initial;std::set<std::string> visited;
            Json obstacles=Json::object(),removed=Json::array();
            for(;;) {
                require(visited.size()<256 && visited.insert(current).second,"Gate state cycle");
                const auto &state=*states.at(current);
                require(state.at("stateType")==0 && !state.at("isComplexAnimation").get<bool>() &&
                        !state.at("isSpeedBasedByParam").get<bool>(),"Unsupported gate animation mode");
                require(state.at("behaviors").is_array(),"Gate behavior list unavailable");
                std::vector<const Json *> changes;
                for(const auto &b:state.at("behaviors")) {
                    auto kind=b.at("kind").get<std::string>();
                    if(kind=="visual" || kind=="audio")continue;
                    require(kind=="navigation_obstacle","Unresolved gate spatial behavior");
                    require(!b.at("normalizedTimeFlowBasedActive").get<bool>() &&
                            !b.at("canLoopActive").get<bool>() && b.at("timeFlowSwitch")==0 &&
                            b.at("time").get<double>()==0,"Delayed gate obstacle mutation unsupported");
                    changes.push_back(&b);
                }
                std::set<unsigned> changed;
                for(const auto *b:changes) {
                    const auto id=b->at("innerId").get<unsigned>();
                    require(changed.insert(id).second,"Conflicting obstacle mutations in one state");
                    const auto key=std::to_string(id);const int action=b->at("ctrlType");
                    if(action==0) {
                        require(b->at("obstacleShape")==0,"Non-box navigation obstacle unsupported");
                        for(const auto &n:b->at("size"))require(n.get<double>()>0,"Invalid obstacle size");
                        obstacles[key]=*b;
                    } else if(action==1) {
                        obstacles.erase(key);removed.push_back(id);
                    } else throw std::runtime_error("Navigation rebake is not an obstacle removal");
                }
                const Json *next=nullptr;int priority=std::numeric_limits<int>::min();
                for(const auto &t:state.at("transitions")) {
                    const auto truth=test_group(t.at("conditionGroup"),facts);
                    require(truth>=0,"Gate transition facts unresolved");
                    if(!truth)continue;
                    const int p=t.at("priority");
                    if(next && p==priority)throw std::runtime_error("Ambiguous gate transition");
                    if(!next || p>priority){next=&t;priority=p;}
                }
                if(!next)return Json{{"view",current},{"obstacles",obstacles},{"removed",removed}};
                const auto &setting=next->at("transitionSetting");
                require(!setting.at("hasExitTime").get<bool>() ||
                        (state.at("totalTime").get<double>()>0 && !state.at("isLoop").get<bool>()),
                        "Unbounded gate transition timing");
                current=next->at("targetStateName").get<std::string>();
            }
        };
        const auto closed=project(closed_facts),open=project(open_facts);
        require(closed.at("view")!=open.at("view") && !closed.at("obstacles").empty() &&
                closed.at("obstacles").size()<=32 && open.at("obstacles").empty(),
                "No complete navigation obstruction removal");
        std::set<unsigned> removed;
        for(const auto &id:open.at("removed"))removed.insert(id.get<unsigned>());
        for(const auto &[key,obstacle]:closed.at("obstacles").items())
            require(removed.contains(obstacle.at("innerId").get<unsigned>()),"Closed obstacle not removed");
        result={{"verified",true},{"reason","authored-navigation-obstacle-add-remove"},
                {"closed_view",closed.at("view")},{"open_view",open.at("view")},
                {"obstacles",closed.at("obstacles")},{"requires_settled_view",true},
                {"animation_collision_projected",false}};
    } catch(const std::exception &e) {result["reason"]=e.what();}
    return result;
}
} // namespace endfield_map::assets
