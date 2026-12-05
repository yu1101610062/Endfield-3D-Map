#include "assets/scene.hpp"
#include "mechanisms/authoring.hpp"
#include <iostream>
using namespace endfield_map::assets;
namespace {
void check(bool value,const char *message) {if(!value)throw std::runtime_error(message);}
Json row(std::string name,int type=32) {
    return {{"entityType",type},{"detailId",std::move(name)},
        {"position",{{"x",1},{"y",2},{"z",3}}},{"rotation",{{"x",0},{"y",0},{"z",0}}}};
}
}
int main() {
    try {
        const Json levels={{"unseen_scene",{{"idNum",42},{"id","unseen_scene"}}}};
        Json registry={{"worldEntityBriefInfos",{
            {"4200000001",row("int_door_existing")},
            {"4200000002",row("int_invisible_collider_custom")},
            {"4200000003",row("int_modelonly_generic")},
            {"4200000004",row("int_collection_decoy")},
            {"4200000005",row("non_interactive",4)}}},
            {"m_scriptEntityIdList",Json::array({{{"scriptIdGlobal",4200000099ULL},{"slotId",7}}})},
            {"m_scriptEntityBriefInfo",Json::array({row("int_empty_script_body")})}};
        std::vector<std::string> warnings;
        auto ui=build_mechanisms(levels,registry,Json::object(),Json::object(),warnings);
        auto all=build_mechanisms(levels,registry,Json::object(),Json::object(),warnings,true);
        check(ui.at("unseen_scene").size()==1,"UI filtering fixture is not selective");
        check(all.at("unseen_scene").size()==5,"Capability inventory lost model, collider, collectible or script entries");
        check(warnings.empty(),"Valid inventory introduced warnings");
        const auto original=all.at("unseen_scene");
        for(auto &[id,value]:registry["worldEntityBriefInfos"].items())
            value["detailId"]="renamed_arbitrary_template";
        const auto renamed=build_mechanisms(levels,registry,Json::object(),Json::object(),warnings,true).at("unseen_scene");
        check(renamed.size()==original.size(),"Renaming a template changed capability discovery coverage");
        for(size_t i=0;i<original.size();++i) {
            check(original[i]["id"]==renamed[i]["id"] && original[i]["position"]==renamed[i]["position"],
                  "Renaming changed source identity or geometry");
        }
        const auto &script=original.back();
        check(script["entity_id"].is_null() && script["script_id"]==4200000099ULL && script["slot_id"]==7,
              "Script identity was replaced with an invented entity ID");
        check(endfield_map::mechanisms::authoring::marker_key(script)!=0,
              "Complete inventory cannot resolve a stable script key");
        std::cout<<"Complete interactive inventory and rename invariance passed\n";
        return 0;
    }catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}
}
