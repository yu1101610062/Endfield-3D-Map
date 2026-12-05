#include "scene.hpp"
#include <cmath>
#include <cctype>

namespace endfield_map::assets {
namespace {
bool includes(const std::string &n, std::initializer_list<const char *> words) {
    for (auto w : words)
        if (n.find(w) != n.npos)
            return true;
    return false;
}
bool starts(const std::string &n, std::initializer_list<const char *> words) {
    for (auto w : words)
        if (n.starts_with(w))
            return true;
    return false;
}
std::string identifier(const Json &j) {
    if (j.is_string())
        return j.get<std::string>();
    return j.is_null() ? "" : j.dump();
}
Json point(const Json &j) {
    if (!j.is_object())
        return nullptr;
    for (auto key : {"x", "y", "z"})
        if (!j.contains(key) || !j[key].is_number() || !std::isfinite(j[key].get<double>()))
            return nullptr;
    return Json::array({j["x"], j["y"], j["z"]});
}
} // namespace
Json classify_template(std::string name) {
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    if (name.empty() || name == "spaceship_guest_modle")
        return nullptr;
    if (starts(name, {"int_doodad_",
                      "int_collection_",
                      "int_trchest_",
                      "int_drop_",
                      "int_narrative_",
                      "int_trigger_dnarrative_",
                      "int_footprint_",
                      "int_scannable_",
                      "int_snapshot_",
                      "int_modelonly",
                      "int_model_",
                      "int_empty",
                      "int_goldcoin",
                      "int_narratvie_",
                      "int_woodenbox_",
                      "int_weekraid_ore_",
                      "int_weekraid_bosstreasure",
                      "int_battle_common",
                      "int_invisible_collider",
                      "int_hidden_mark",
                      "int_mazemarker",
                      "int_mission_beacon",
                      "int_abilityentity_spawn",
                      "int_trigger_volume_monster",
                      "int_monster_heart",
                      "int_small_butterfly",
                      "int_stain",
                      "int_fac_travel_pole",
                      "int_system_inn_",
                      "int_system_snapshot",
                      "int_system_gender_change",
                      "int_vending_machine_",
                      "int_option_proxy",
                      "int_event_trigger",
                      "int_checkpoint",
                      "int_activity_snap_shot",
                      "int_system_simulation_training"}))
        return nullptr;
    if (includes(name, {"collection_coin", "navbake"}) || name.ends_with("_empty_effect"))
        return nullptr;
    if (name.starts_with("int_shards_") && includes(name, {"box", "wooden"}))
        return nullptr;
    if (name.starts_with("int_system_spaceship_") && !includes(name, {"door", "portal"}))
        return nullptr;
    if (includes(name, {"rope_port"}))
        return {"rope", name.find("bottom") == name.npos ? "绳索上端" : "绳索下端"};
    if (includes(name, {"travel_pole", "zipline", "cableway"}))
        return {"rope", "缆绳／滑索"};
    if (includes(name, {"rainbow_mushroom"}))
        return {"bridge", "彩虹桥机关"};
    if (includes(name, {"painting_scroll"}))
        return {"puzzle", "画卷造路入口"};
    if (includes(name, {"jump_mushroom"}))
        return {"jump", "弹跳蘑菇"};
    if (includes(name, {"jumpmachine"}))
        return {"jump", "弹射／跳跃"};
    if (includes(name, {"lifter_button"}))
        return {"switch", "呼梯按钮"};
    if (includes(name, {"switch_mushroom"}))
        return {"switch", "蘑菇开关"};
    if (name.starts_with("int_switch_"))
        return {"switch", "开关／控制器"};
    if (includes(name, {"lifter", "elevator", "forklift"}))
        return {"lift", "升降装置"};
    if (includes(name, {"bridge", "gantry", "crane"}))
        return {"bridge", "桥梁／吊装"};
    if (includes(name,
                 {"platform", "movingplat", "stageboard", "raft", "kite_station", "kite_platform", "seesaw",
                  "telescopic", "water_volume_floater", "moving_cube", "move_bamboo", "anim_floor"}))
        return {"platform", "移动平台"};
    if (includes(name, {"portal", "campfire", "dungeon_exit", "dungeon_entry", "blackbox_entry",
                        "dungeon_spot", "week_raid_entry", "dungeon_battle_entry"}))
        return {"portal", "传送／出入口"};
    if (includes(name, {"door", "window_wuling"}))
        return {"door", "门／通道"};
    if (includes(name, {"switch", "button", "terminal", "controller", "pressure_board", "pressureboard",
                        "trigger_button", "controlled_swich"}))
        return {"switch", "开关／控制器"};
    if (includes(name,
                 {"breakfloor", "unstable", "trap", "fence", "wall", "obstaclerock", "explosion", "explosive",
                  "bomb", "laser", "fire_wall", "steam_blocker", "destructible", "erosion", "rolling_stone"}))
        return {"obstacle", "障碍／环境机关"};
    if (includes(name, {"puzzle",     "rune_",        "painting",   "lock",          "spore_mushroom",
                        "drawing",    "water_volume", "waterwheel", "water_hydrant", "water_gun",
                        "waterdrone", "purification", "aether_",    "repair_",       "fixable_",
                        "kickable",   "for_box_game", "matrix_",    "maze_",         "spot_difference",
                        "swordlight", "hydrant",      "electric",   "new_e_virtual", "leader_butterfly"}))
        return {"puzzle", "解谜装置"};
    return {"device", "交互装置"};
}
Json build_mechanisms(const Json &levels, const Json &registry, const Json &marks, const Json &track,
                      std::vector<std::string> &warnings, bool include_all_interactives) {
    require(levels.is_object() && registry.is_object() && marks.is_object() && track.is_object(),
            "Invalid installed mechanism tables");
    Json result = Json::object();
    std::map<std::int64_t, std::string> names;
    for (auto &[name, row] : levels.items()) {
        result[name] = Json::array();
        names[row.at("idNum").get<std::int64_t>()] = row.value("id", name);
    }
    auto scene_of = [&](const std::string &id) -> std::string {
        try {
            auto i = names.find(std::stoll(id) / 100000000);
            if (i != names.end())
                return i->second;
        } catch (const std::exception &) {
        }
        return {};
    };
    std::map<std::pair<std::string, std::string>, std::set<int>> floors;
    for (auto &[group, rows] : marks.items()) {
        auto scene = scene_of(group);
        if (scene.empty())
            continue;
        require(rows.is_array(), "Invalid mechanism map marks");
        for (auto &row : rows) {
            auto b = row.value("basicData", Json::object());
            if (!b.contains("tierMap") || b["tierMap"].is_null() || b["tierMap"] == false ||
                b["tierMap"] == 0 || b["tierMap"] == "" || !b.contains("tierIndex") ||
                !b["tierIndex"].is_number_integer())
                continue;
            auto vis = row.value("visibilityData", Json::object());
            auto id = vis.is_object() ? vis.value("entityId", Json()) : Json();
            if (id.is_null() || id == 0 || id == "")
                id = b.value("markInstId", Json());
            if (!id.is_null())
                floors[{scene, identifier(id)}].insert(b["tierIndex"].get<int>());
        }
    }
    std::set<std::string> seen;
    auto add = [&](const std::string &id, const Json &row, const std::string &script,
                   const std::string &slot) {
        if (row.value("entityType", 0) != 32)
            return;
        auto name = row.value("detailId", std::string());
        auto category = classify_template(name);
        const bool displayable=!category.is_null();
        if (!displayable && !include_all_interactives)
            return;
        if(!displayable)category={"device","交互实体"};
        const bool scripted = !script.empty();
        auto scene = scene_of(scripted ? script : id),
             uid = scripted ? "script:" + script + ":" + slot : "entity:" + id;
        auto p = point(row.value("position", Json()));
        if (scene.empty() || p.is_null() || !seen.insert(uid).second)
            return;
        auto f = floors.find({scene, id});
        Json tier;
        if (!scripted && f != floors.end() && f->second.size() == 1)
            tier = *f->second.begin();
        result[scene].push_back({{"id", uid},
                                 {"kind", category[0]},
                                 {"label", category[1]},
                                 {"position", p},
                                 {"template_id", name},
                                 {"displayable", displayable},
                                 {"entity_id", scripted ? Json() : Json(id)},
                                 {"rotation", point(row.value("rotation", Json()))},
                                 {"tier_index", tier},
                                 {"targets", Json::array()},
                                 {"state", "unknown"}});
        if (scripted) {
            // Keep the native script identity; it can be resolved when loaded.
            // Do not mistake a slot number for a world entity ID.
            try {
                result[scene].back()["script_id"] = std::stoull(script);
                result[scene].back()["slot_id"] = std::stoul(slot);
            } catch (const std::exception &) {
                warnings.push_back("Invalid script mechanism identity: " + uid);
            }
        }
    };
    auto world_rows = registry.value("worldEntityBriefInfos", Json::object());
    for (auto &[id, row] : world_rows.items())
        add(id, row, {}, {});
    auto ids = registry.value("m_scriptEntityIdList", Json::array()),
         rows = registry.value("m_scriptEntityBriefInfo", Json::array());
    if (ids.size() != rows.size())
        warnings.push_back("Script entity ID and position arrays differ; omitted script markers");
    else
        for (size_t i = 0; i < ids.size(); ++i)
            if (ids[i].contains("scriptIdGlobal") && ids[i].contains("slotId"))
                add({}, rows[i], identifier(ids[i]["scriptIdGlobal"]), identifier(ids[i]["slotId"]));
    for (auto &[key, row] : track.items()) {
        auto scene = row.value("start", std::string()), dest = row.value("end", std::string());
        auto p = point(row.value("pos", Json()));
        if (!result.contains(scene) || !result.contains(dest) || p.is_null())
            continue;
        result[scene].push_back(
            {{"id", "exit:" + key},
             {"kind", "exit"},
             {"label", "跨区通道"},
             {"position", p},
             {"tier_index", nullptr},
             {"targets",
              Json::array({{{"scene_id", dest}, {"condition", row.value("quest", std::string())}}})},
             {"state", "unknown"}});
    }
    return result;
}
} // namespace endfield_map::assets
