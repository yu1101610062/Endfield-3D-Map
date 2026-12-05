#include "operations.hpp"
#include <iostream>
using namespace endfield_map::assets;
namespace {
void check(bool value,const char *message) {if(!value)throw std::runtime_error(message);}
Json capability(Json facts) {
    return {{"schema",1},{"behavior","geometry_effect"},{"semantic","model_facts_assignment"},
        {"component","fixture.NativeComponent"},{"verified",true},{"source","verified-fixture"},
        {"evidence",{{"entry_method","Operate"},{"manual_action","perform-action"}}},
        {"effects",Json::array({{{"dynamic_entity",91},{"future_facts",facts},{"reversible",true},
            {"conditions",{{"kind","map_var"},{"scope","current-map"},{"key_name","gate"},{"compare","eq"},{"value",7}}}}})}};
}
}
int main() {
    try {
        Json inventory=Json::array({{{"entity_id","42"},{"template_id","arbitrary_new_style"}}});
        Json graph={{"nodes",Json::array({{{"id",42},{"capabilities",Json::array({capability({{"shape",7}})})}}})}};
        Json diagnostics;
        auto first=operation_effects(graph,inventory,Json::object(),diagnostics);
        check(first.size()==1 && first[0].facts==Json({{"shape",7}}) && first[0].conditions["value"]==7,
              "Generic effect assignment was replaced with conventional state=1 facts");
        inventory[0]["template_id"]="int_collection_renamed_decoy";
        auto renamed=operation_effects(graph,inventory,Json::object(),diagnostics);
        check(renamed.size()==1 && renamed[0].facts==first[0].facts,"Template name selected effect behavior");
        auto &caps=graph["nodes"][0]["capabilities"];
        caps.push_back(capability({{"another_fact",true}}));
        auto combined=operation_effects(graph,inventory,Json::object(),diagnostics);
        check(combined.size()==1 && combined[0].facts.size()==2,"Compatible same-action assignments did not compose");
        caps.push_back(capability({{"shape",0}}));
        check(operation_effects(graph,inventory,Json::object(),diagnostics).empty() && !diagnostics["unknown"].empty(),
              "Conflicting model assignments manufactured alternative passable shapes");
        caps=Json::array({capability({{"shape",7}})});caps[0]["verified"]=false;
        check(operation_effects(graph,inventory,Json::object(),diagnostics).empty(),"Unverified component reference became an action");
        caps[0]["verified"]=true;caps[0]["effects"][0]["future_facts"]={{"shape","7"}};
        check(operation_effects(graph,inventory,Json::object(),diagnostics).empty(),"String model fact was silently coerced");
        caps[0]=capability({{"shape",7}});
        check(operation_effects(graph,Json::array(),Json::object(),diagnostics).empty(),"Foreign source entity leaked into a scene");
        std::cout<<"Component operation facts, rename invariance and conflicts passed\n";return 0;
    }catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}
}
