#include "effect_states.hpp"
#include <iostream>

using namespace endfield_map::assets;
namespace {
void check(bool ok, const char *message) { if (!ok) throw std::runtime_error(message); }
Json condition(std::string key, int expected, int comparison = 0) {
    return {{"key", key}, {"comparison", comparison}, {"isInvert", false},
            {"conditionValue", {{"type", 2}, {"intValue", expected},
                                {"floatValue", 0.f}, {"boolValue", false}}}};
}
Json transition(std::string target, Json conditions, int priority = 0) {
    return {{"targetStateName", target}, {"priority", priority},
            {"conditionGroup", {{"logic", 0}, {"conditions", conditions}}},
            {"transitionSetting", {{"hasExitTime", false},{"blendDuration",0.f}}}};
}
Json activate(std::string node, bool active, float time = 0) {
    return {{"kind", "set_active"}, {"gameObjName", node}, {"active", active},
            {"time", time}, {"normalizedTimeFlowBasedActive", false}};
}
Json state(std::string name, bool start, Json actions, Json transitions) {
    return {{"stateName", name}, {"isStartingNode", start}, {"isHaveClip", false},
            {"isComplexAnimation", false}, {"stateType", 0}, {"clipSegments", nullptr},
            {"behaviors", actions}, {"transitions", transitions}};
}
Json graph(Json states) {
    return {{"modelAnimatorDatas", Json::array({
        {{"modelName", "$$ROOT$$"},
         {"layerFsmDatas", Json::array({{{"hasAnimClip", false}, {"weight", 1.f},
                                          {"stateDatas", states}}})}}})}};
}
Json example() {
    return graph(Json::array({
        state("origin", true, Json::array(), Json::array({
            transition("absent", Json::array()),
            transition("present", Json::array({condition("shape", 0, 1)}))})),
        state("absent", false, Json::array({activate("Stump", true), activate("Span", false)}),
              Json::array({transition("present", Json::array({condition("shape", 0, 1)}))})),
        state("present", false, Json::array({activate("Stump", false), activate("Span", true)}),
              Json::array({transition("absent", Json::array({condition("shape", 0)}))}))}));
}
void projection_tests() {
    auto g = example();
    check(effect_current_state_immediate(g,{{"shape",1}}),"Immediate static state graph required a nonexistent animation");
    auto delayed=g;
    delayed["modelAnimatorDatas"][0]["layerFsmDatas"][0]["stateDatas"][2]["behaviors"][0]["time"]=1.f;
    check(!effect_current_state_immediate(delayed,{{"shape",1}}),"Owner property update proved a delayed surface already active");
    delayed=g;
    delayed["modelAnimatorDatas"][0]["layerFsmDatas"][0]["stateDatas"][0]["transitions"][0]["transitionSetting"]["blendDuration"]=.3f;
    check(!effect_current_state_immediate(delayed,{{"shape",1}}),"Blended state was treated as an immediate current form");
    check(effect_integer_state_candidates(g, "shape") == std::vector<int>{0},
          "State values were inferred from conventional open/closed numbers");
    auto candidates = graph(Json::array({
        state("entry", true, Json::array(), Json::array({
            transition("entry", Json::array({condition("state", 7)})),
            transition("entry", Json::array({condition("state", -4)})),
            transition("entry", Json::array({condition("state", 7), condition("other", 99)}))}))}));
    check(effect_integer_state_candidates(candidates, "state") == std::vector<int>({-4, 7}) &&
          effect_integer_state_candidates(candidates, "absent").empty(),
          "Model-state candidates mixed unrelated facts or assumed binary states");
    auto on = resolve_effect_shapes(g, {{"shape", 1}});
    check(on.at("verified"), "Verified future assignment was rejected");
    check(on.at("shapes").size() == 1, "Equivalent paths were not deduplicated");
    check(on.at("shapes").at(0).at("active_nodes").at("Span") == true &&
          on.at("shapes").at(0).at("active_nodes").at("Stump") == false,
          "Mutually exclusive shape states were overlaid");
    auto off = resolve_effect_shapes(g, {{"shape", 0}});
    check(off.at("verified") && off.at("shapes").at(0).at("active_nodes").at("Span") == false,
          "Delete effect did not remove the span");
    check(resolve_effect_shapes(g, Json::object()).at("verified") == false,
          "Missing runtime fact became zero");
    check(resolve_effect_shapes(g, {{"shape", true}}).at("verified") == false,
          "Boolean masqueraded as integer state");
    auto child_model = g;
    child_model["modelAnimatorDatas"][0]["modelName"] = "SubModel";
    auto child_projection = resolve_effect_shapes(child_model, {{"shape", 1}});
    check(child_projection.at("verified") == false &&
          child_projection.at("reason") == "model-animator-scope-unconfirmed",
          "Child-model node paths were interpreted relative to the prefab root");
    child_model["modelAnimatorDatas"][0].erase("modelName");
    check(resolve_effect_shapes(child_model, {{"shape", 1}}).at("verified") == false,
          "Missing animator scope became the prefab root");
    auto &states = g["modelAnimatorDatas"][0]["layerFsmDatas"][0]["stateDatas"];
    states[2]["transitions"].push_back(transition("absent", Json::array({condition("unknown", 1),
                                                                                   condition("shape", 0)})));
    check(resolve_effect_shapes(g, {{"shape", 1}}).at("verified"),
          "False AND unknown should remain false");
    states[2]["transitions"].push_back(transition("absent", Json::array({condition("unknown", 1)})));
    check(resolve_effect_shapes(g, {{"shape", 1}}).at("verified") == false,
          "Unknown outgoing transition yielded a verified stable shape");
    g = example();
    g["modelAnimatorDatas"][0]["layerFsmDatas"][0]["stateDatas"][0]["behaviors"] =
        Json::array({activate("Span", true, 5.f)});
    check(resolve_effect_shapes(g, {{"shape", 0}}).at("verified") == false,
          "A delayed action fired after leaving its state");
    g = example();
    g["modelAnimatorDatas"][0]["layerFsmDatas"][0]["stateDatas"][2]["isHaveClip"] = true;
    check(resolve_effect_shapes(g, {{"shape", 1}}).at("verified") == false,
          "Uninterpreted geometry animation was accepted");
    g = example();
    g["modelAnimatorDatas"][0]["layerFsmDatas"][0]["stateDatas"][2]["isLoop"] = true;
    check(resolve_effect_shapes(g, {{"shape", 1}}).at("verified") == false,
          "A looping activation timeline became a stable support");
    g = graph(Json::array({state("loop", true, Json::array({activate("Span", true)}),
                                Json::array({transition("loop", Json::array())}))}));
    check(resolve_effect_shapes(g, Json::object()).at("verified") == false,
          "An endless transition cycle became a stable support");
    g = graph(Json::array({
        state("origin", true, Json::array(), Json::array({transition("a", Json::array()),
                                                        transition("b", Json::array())})),
        state("a", false, Json::array({activate("SpanA", true), activate("SpanB", false)}), Json::array()),
        state("b", false, Json::array({activate("SpanA", false), activate("SpanB", true)}), Json::array())}));
    auto separate = resolve_effect_shapes(g, Json::object());
    check(separate.at("verified") && separate.at("shapes").size() == 2,
          "Alternative future states were lost");
    for (const auto &shape : separate.at("shapes"))
        check(shape.at("active_nodes").at("SpanA") != shape.at("active_nodes").at("SpanB"),
              "Alternative future supports were merged");
    auto movable = activate("Deck", true);
    movable["kind"] = "movable_surface";
    g = graph(Json::array({state("ready", true,
        Json::array({movable}), Json::array())}));
    auto component = resolve_effect_shapes(g, Json::object());
    check(component.at("verified") &&
          component.at("shapes")[0]["active_nodes"]["Deck"] == true &&
          component.at("shapes")[0]["movable_surfaces"]["Deck"] == true,
          "MovableSurface did not activate its named GameObject");
    auto opposing = activate("Deck", false);
    g["modelAnimatorDatas"][0]["layerFsmDatas"][0]["stateDatas"][0]["behaviors"].push_back(opposing);
    check(!resolve_effect_shapes(g, Json::object()).at("verified").get<bool>(),
          "Conflicting SetActive and MovableSurface actions were accepted");
}
void gate_tests() {
    auto obstacle=[](int action,unsigned id) {
        return Json{{"kind","navigation_obstacle"},{"ctrlType",action},{"innerId",id},
                    {"obstacleShape",0},{"obstacleType",0},{"size",{4,5,2}},
                    {"localCenter",{0,2.5,0}},{"localRotation",{0,0,0}},
                    {"normalizedTimeFlowBasedActive",false},{"canLoopActive",false},
                    {"timeFlowSwitch",0},{"time",0}};
    };
    auto g=graph(Json::array({
        state("opaque",true,Json::array({obstacle(0,7)}),
              Json::array({transition("opening",Json::array({condition("state",1)}))})),
        state("opening",false,Json::array(),Json::array({transition("clear",Json::array())})),
        state("clear",false,Json::array({obstacle(1,7)}),
              Json::array({transition("opaque",Json::array({condition("state",0)}))}))}));
    auto &states=g["modelAnimatorDatas"][0]["layerFsmDatas"][0]["stateDatas"];
    for(auto &s:states){s["isSpeedBasedByParam"]=false;s["totalTime"]=2.f;s["isLoop"]=false;s["isHaveClip"]=true;}
    states[1]["transitions"][0]["transitionSetting"]["hasExitTime"]=true;
    auto binding=resolve_gate_projection(g,{{"state",0}},{{"state",1}});
    check(binding.at("verified") && binding.at("open_view")=="clear" &&
          binding.at("closed_view")=="opaque" && binding.at("obstacles").size()==1 &&
          binding.at("animation_collision_projected")==false,
          "Authored add/remove binding relied on particular state names or projected unknown animation");
    states[2]["behaviors"][0]["innerId"]=8;
    check(resolve_gate_projection(g,{{"state",0}},{{"state",1}}).at("verified")==false,
          "An unrelated obstacle removal opened this gate");
    states[2]["behaviors"][0]["innerId"]=7;
    states[1]["transitions"].push_back(transition("opaque",Json::array({condition("quest",1)})));
    check(resolve_gate_projection(g,{{"state",0}},{{"state",1}}).at("verified")==false,
          "Unresolved gate state conditions were ignored");
}
void malformed_tests() {
    for (const auto &bytes : {Bytes{}, Bytes{7}, Bytes{0}, Bytes{255}}) {
        bool rejected = false;
        try { (void)parse_effect_states(bytes, [](unsigned) { return std::string{}; }); }
        catch (const std::exception &) { rejected = true; }
        check(rejected, "Truncated or unsupported format was accepted");
    }
}
void movable_surface_decoder_test() {
    // One complete MemoryPack model with union 14. This guards the union tag,
    // inherited field order, declared member count and behavior type together.
    Bytes bytes;
    auto put = [&]<class T>(T value) {
        const auto size = bytes.size(); bytes.resize(size + sizeof(T));
        std::memcpy(bytes.data() + size, &value, sizeof(T));
    };
    auto object = [&](unsigned n) { put(std::uint8_t(n)); };
    auto count = [&](int n) { put(std::int32_t(n)); };
    auto string = [&](unsigned n = 0xffffffffu) { put(n); };
    auto boolean = [&](bool v) { put(std::uint8_t(v)); };
    object(7);
    for (int i = 0; i < 4; ++i) count(-1);
    count(1); object(2); count(1); object(5);
    boolean(false); count(0); string(0);
    count(1); object(20); boolean(false); string(); string();
    count(1); object(14); object(8);
    boolean(false); boolean(false); boolean(false); put(0.f); count(0);
    const auto type_offset = bytes.size(); count(17);
    boolean(true); string(1); count(-1);
    for (int i = 0; i < 8; ++i) boolean(i == 5);
    put(0.f); put(1.f); string(); string(2); count(0); put(0.f); count(0);
    put(1.f); string(3); string(4); boolean(false);
    auto lookup = [](unsigned i) {
        return std::array<std::string, 5>{"layer", "Deck", "ready", "$$ROOT$$", "test"}.at(i);
    };
    const auto model = parse_effect_states(bytes, lookup);
    const auto projected = resolve_effect_shapes(model, Json::object());
    check(projected.at("verified") &&
          projected.at("shapes")[0]["movable_surfaces"]["Deck"] == true &&
          projected.at("shapes")[0]["active_nodes"]["Deck"] == true,
          "MovableSurface MemoryPack payload lost its GameObject activation");
    bytes[type_offset] = 3;
    bool rejected = false;
    try { (void)parse_effect_states(bytes, lookup); }
    catch (const std::exception &) { rejected = true; }
    check(rejected, "MovableSurface tag/type mismatch was accepted");
}
// Optional installed-resource check, without committing any game assets. The
// caller supplies an extracted controller and its matching string-pool cache.
void installed_check(const char *model_path, const char *pool_root) {
    std::map<unsigned, Bytes> pages;
    auto lookup = [&](unsigned index) {
        const unsigned page = index / 4000, slot = index % 4000;
        auto [it, fresh] = pages.try_emplace(page);
        if (fresh) {
            auto bytes = read_file(std::filesystem::path(pool_root) /
                                   ("StringPool" + std::to_string(page) + ".byte"));
            Cursor h(bytes); if (!page) h.skip(4);
            check(h.text(4) == "USPC" && h.get<unsigned>() == 1 && h.get<unsigned>() == 1,
                  "Unsupported string-pool page");
            const auto count = h.get<unsigned>(), size = h.get<unsigned>(), packed = h.get<unsigned>();
            it->second = lz4_decode(h.take(packed), size);
            check(Cursor(it->second).get<unsigned>() == count, "String-pool count mismatch");
        }
        Cursor c(it->second); const auto count = c.get<unsigned>();
        check(slot < count, "String slot out of range");
        c.skip(slot * 4); const auto offset = c.get<unsigned>(); c.seek(4 + count * 4 + offset);
        return c.text(c.get<unsigned>());
    };
    const auto decoded = parse_effect_states(read_file(model_path), lookup);
    auto shape = resolve_effect_shapes(decoded, {{"state", 1}, {"EffectStatus", 0}});
    check(shape.at("verified") && !shape.at("shapes").empty(), "Installed future shape was not verified");
    std::cout << shape.dump(2) << '\n';
}
} // namespace
int main(int argc, char **argv) {
    try {
        projection_tests(); gate_tests(); malformed_tests(); movable_surface_decoder_test();
        if (argc == 3) installed_check(argv[1], argv[2]);
        std::cout << "Effect state tests passed\n"; return 0;
    } catch (const std::exception &e) { std::cerr << e.what() << '\n'; return 1; }
}
