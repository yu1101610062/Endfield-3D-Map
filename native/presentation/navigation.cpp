#include "ui.hpp"
#include "structure.hpp"
#include <cstdio>
namespace endfield_map::presentation {
void Ui::draw_navigation(ImDrawList *draw, const View &view, int mode, const SceneData &scene) {
    using navigation::Status;
    if (navigation_target.status == TrackingStatus::none)
        return;
    auto r = view.rect;
    const auto cyan = IM_COL32(95, 255, 224, 255), amber = IM_COL32(255, 195, 75, 255),
               puzzle_color = IM_COL32(193, 139, 255, 255),
               next_color = IM_COL32(255, 116, 78, 255), shadow = IM_COL32(4, 15, 21, 235);
    const auto observations = state().mechanisms.load();
    const auto observation_time = GetTickCount64();
    const bool observations_current = observations && !observations->stale &&
        observations->generation == scene.generation && observations->scene == scene_id &&
        observation_time >= observations->received_ms && observation_time - observations->received_ms <= 6500;
    auto availability = [&](std::uint64_t id) {
        std::optional<mechanisms::Availability> value;
        if (observations_current)
            for (const auto &device : observations->devices)
                if (device.id == id) {
                    if (value && *value != device.availability)
                        return mechanisms::Availability::unknown;
                    value = device.availability;
                }
        return value.value_or(mechanisms::Availability::unknown);
    };
    auto is_puzzle = [&](std::uint64_t id) {
        if(observations_current) for(const auto &d:observations->devices) if(d.id==id) return d.manual_puzzle;
        return false;
    };
    const navigation::Segment *next_action = nullptr;
    float approach_distance = 0;
    if (route && !route->updating &&
        (route->status == Status::ready || route->status == Status::approach_only)) {
        for (const auto &s : route->segments) {
            if(s.state_pending) break;
            if (s.action != navigation::Action::walk) {
                next_action = &s;
                break;
            }
            approach_distance += std::hypot(s.b.x - s.a.x, s.b.y - s.a.y, s.b.z - s.a.z);
        }
    }
    const bool jumping = next_action && (next_action->action == navigation::Action::jump ||
                                         next_action->action == navigation::Action::drop);
    const bool activating = next_action && next_action->action == navigation::Action::activate;
    const char *entry_name = activating ? (next_action->manual_transport ? "平台按钮" :
        next_action->manual_puzzle ? "解谜操作区" : "开关位置") : jumping ? "起跳点" : "装置入口";
    if (route) {
        for (const auto &s : route->segments) {
            if (mode == 3 && std::min(s.a.y, s.b.y) > view.center.y + view.height_band)
                continue;
            if (mode == 3 && std::max(s.a.y, s.b.y) < view.center.y - view.height_band)
                continue;
            if (route->endpoint == navigation::Endpoint::flight && &s == &route->segments.back() &&
                !route->final_arc.empty() && (s.action == navigation::Action::jump || s.action == navigation::Action::drop)) {
                for (size_t k=1; k<route->final_arc.size(); ++k) {
                    auto a=view.project(route->final_arc[k-1]), b=view.project(route->final_arc[k]);
                    if (clip_guide(r,a,b)) {
                        draw->AddLine({a[0],a[1]}, {b[0],b[1]}, shadow, 5);
                        draw->AddLine({a[0],a[1]}, {b[0],b[1]}, amber, 2.5f);
                    }
                }
                state().drawn_route_segments.fetch_add(1);
                continue;
            }
            auto a = view.project(s.a), b = view.project(s.b);
            const auto actual_start = a;
            if (s.action == navigation::Action::activate) {
                // Interaction is deliberately a zero-length event. Draw it at
                // its physical anchor before line clipping can discard it.
                if (r.contains(a[0], a[1])) {
                    auto color = availability(s.device) == mechanisms::Availability::open ? cyan : amber;
                    if(s.manual_puzzle && !s.state_pending) color=puzzle_color;
                    draw->AddCircleFilled({a[0], a[1]}, 8, shadow, 16);
                    draw->AddQuad({a[0]-6,a[1]}, {a[0],a[1]-6}, {a[0]+6,a[1]}, {a[0],a[1]+6}, color, 2);
                    draw->AddCircleFilled({a[0],a[1]}, 2, color, 8);
                    state().drawn_route_segments.fetch_add(1);
                }
                continue;
            }
            if (!clip_guide(r, a, b))
                continue;
            auto p = ImVec2{a[0], a[1]}, q = ImVec2{b[0], b[1]};
            bool conditional = s.needs_check || route->updating || s.state_pending ||
                               route->status == Status::approach_only ||
                               (s.device && availability(s.device) != mechanisms::Availability::open);
            auto color = conditional ? amber : cyan;
            if(s.manual_puzzle && !s.state_pending) color=puzzle_color;
            draw->AddLine(p, q, shadow, 5);
            if (conditional) {
                float len = std::hypot(q.x - p.x, q.y - p.y);
                int n = std::max(1, int(len / 6));
                for (int j = 0; j < n; j += 2) {
                    float f = j / float(n), t = std::min(1.f, (j + 1.f) / n);
                    draw->AddLine({p.x + (q.x - p.x) * f, p.y + (q.y - p.y) * f},
                                  {p.x + (q.x - p.x) * t, p.y + (q.y - p.y) * t}, color, 2.5f);
                }
            } else
                draw->AddLine(p, q, color, 2.5f);
            if (s.action != navigation::Action::walk) {
                // Clipping a route line must never move its physical launch point
                // onto the viewport edge. The next action gets its own marker below.
                if (&s != next_action && r.contains(actual_start[0], actual_start[1]))
                    draw->AddCircle({actual_start[0], actual_start[1]}, 4, color, 12, 2);
                float len = std::hypot(q.x - p.x, q.y - p.y);
                if (len > 12) {
                    float x = (q.x - p.x) / len, y = (q.y - p.y) / len;
                    draw->AddTriangleFilled(q, {q.x - 8 * x + 4 * y, q.y - 8 * y - 4 * x},
                                            {q.x - 8 * x - 4 * y, q.y - 8 * y + 4 * x}, color);
                }
            }
            state().drawn_route_segments.fetch_add(1);
        }
        if (route->endpoint != navigation::Endpoint::ground && route->selected >= 0) {
            auto goal = view.project({navigation_target.x,navigation_target.y,navigation_target.z});
            if (r.contains(goal[0],goal[1])) {
                draw->AddCircleFilled({goal[0],goal[1]}, 8, shadow);
                draw->AddCircle({goal[0],goal[1]}, 6, amber, 20, 2);
                draw->AddText({goal[0]+9,goal[1]-6}, amber, "悬空目标");
            }
        }
        for (int i = 0; i < int(route->candidates.size()); ++i) {
            bool chosen = i == route->selected;
            auto xy = view.project(route->candidates[i].point);
            if (!r.contains(xy[0], xy[1]))
                continue;
            if (!chosen && route->selected >= 0 && mode != 0)
                continue;
            float radius = chosen ? 8.f : 4.f;
            auto color = chosen ? cyan : IM_COL32(255, 195, 75, 150);
            draw->AddCircleFilled({xy[0], xy[1]}, radius + 2, shadow);
            draw->AddQuad({xy[0], xy[1] - radius}, {xy[0] + radius, xy[1]}, {xy[0], xy[1] + radius},
                          {xy[0] - radius, xy[1]}, color, 2);
            if (chosen)
                draw->AddCircleFilled({xy[0], xy[1]}, 2.5f, color);
        }
        if (next_action && (mode != 3 || std::abs(next_action->a.y - view.center.y) <= view.height_band)) {
            const auto xy = view.project(next_action->a);
            if (r.contains(xy[0], xy[1])) {
                ImVec2 point{xy[0], xy[1]};
                draw->AddCircleFilled(point, 9, shadow, 20);
                draw->AddCircle(point, 7, next_color, 20, 2.5f);
                draw->AddCircleFilled(point, 2.5f, next_color, 12);
                std::string label;
                if (activating)
                    label = availability(next_action->device) == mechanisms::Availability::open
                                ? "已开启 · 正在更新路线"
                                : approach_distance > 1.5f ? "前往并开启机关" : "操作开关 · 等待实际开启";
                else {
                    label = route->status == Status::approach_only ? "后半程" : "下一";
                    label += entry_name;
                }
                if (route->status == Status::ready && approach_distance > 1.5f) {
                    char distance[40];
                    std::snprintf(distance, sizeof(distance), " · %.0fm", approach_distance);
                    label += distance;
                }
                auto *font = ImGui::GetFont();
                float wrap = std::max(40.f, std::min(200.f, r.w - 12));
                auto size = font->CalcTextSizeA(12, wrap, wrap, label.c_str());
                ImVec2 label_pos{
                    std::clamp(point.x + 11, r.x + 4, std::max(r.x + 4, r.x + r.w - size.x - 4)),
                    std::clamp(point.y - size.y - 7, r.y + 4, std::max(r.y + 4, r.y + r.h - size.y - 4))};
                draw->AddRectFilled({label_pos.x - 3, label_pos.y - 2},
                                    {label_pos.x + size.x + 3, label_pos.y + size.y + 2}, shadow, 3);
                draw->AddText(font, 12, label_pos, next_color, label.c_str(), nullptr, wrap);
            }
        }
    }
    if (mode != 0)
        return;
    std::string text;
    if (!route) {
        auto p=navigation_worker.progress_channel()->latest.load();
        if(p && same_target(p->target,navigation_target) && (p->active || p->cancelled)) text=navigation::progress_text(*p);
        else text = navigation_target.status == TrackingStatus::tracked ? "正在规划到追踪点…" : "追踪信息暂不可用";
    }
    else if(route->updating) {
        auto p=navigation_worker.progress_channel()->latest.load();
        text=route->support_pending ? "当前落脚面暂未匹配 · 保留参考路线"
             : route->mechanisms_pending ? "路线机关不可用 · 原路线仅供参考"
                                      : "已偏离路线 · 原路线供参考";
        if(p && p->active) text+="\n"+navigation::progress_text(*p);
        else text+=route->support_pending ? "\n落地后继续跟随或更新" : "\n等待落地或重新规划";
    } else {
        switch (route->status) {
        case Status::none:
            return;
        case Status::unavailable:
            text = "导航数据暂不可用";
            break;
        case Status::pending:
            text = "正在读取追踪点…";
            break;
        case Status::other_scene:
            text = "追踪点位于其他地图";
            break;
        case Status::choose_floor:
            text = "目标层待确认 · Alt + / − 切换";
            break;
        case Status::no_target_surface:
            text = "目标附近未找到可站立面";
            break;
        case Status::airborne:
            text = "等待落地后重新规划";
            break;
        case Status::no_route:
            text = route->error == "navigation-graph-disconnected"
                       ? "当前路网尚未连通到目标\n仅确认机关状态仍不足以接通路线"
                       : route->error == "mechanism-disconnected"
                       ? "当前路线仍未接通\n未找到可达的机关接通方案" : "当前路网未连通";
            break;
        case Status::conditions_unconfirmed:
            text = route->error == "mechanism-search-limit"
                       ? "机关搜索达到上限\n尚未判定能否到达，可重新规划"
                       : route->error == "current-support-unconfirmed"
                           ? "当前落脚面或机关状态尚未确认"
                           : "机关状态未确认\n暂未找到已确认可通行的路线";
            break;
        case Status::approach_only: {
            char info[128];
            std::snprintf(info, sizeof(info),
                          "找到上方通路 · 平台高 %.1fm\n起点至该平台尚未连通，仅显示后半程",
                          route->approach.y);
            text = info;
            break;
        }
        case Status::arrived:
            text = "已到达目标附近";
            break;
        default: {
            char b[96];
            const bool unchecked = std::any_of(route->segments.begin(),route->segments.end(),
                [](const auto &segment){return segment.needs_check && !segment.manual_puzzle;});
            std::snprintf(b, sizeof(b), "导航 %.0fm%s", route->distance,
                          unchecked ? " · 含待核实通路" : "");
            text = b;
            break;
        }
        }
        if ((route->status == Status::ready || route->status == Status::arrived) &&
            route->endpoint != navigation::Endpoint::ground) {
            if (route->endpoint == navigation::Endpoint::nearby) {
                char info[180];
                float dy = navigation_target.y-route->destination.y;
                std::snprintf(info,sizeof(info),"%s · 目标%s %.1fm，水平相距 %.1fm",
                    route->status == Status::arrived ? "已到达接近点" : "导航至可达接近点",
                    dy >= 0 ? "高出" : "低于", std::abs(dy),
                    std::hypot(navigation_target.x-route->destination.x,navigation_target.z-route->destination.z));
                text = info;
                text += route->target_visible ? "\n目标方向无遮挡 · 收集方式待确认" : "\n目标方向有遮挡 · 收集方式待确认";
                if (scene_id == "map02_lv011") text += "\n可尝试蜜饼，飞行范围未验证";
            } else if (route->endpoint == navigation::Endpoint::flight)
                text += route->status == Status::arrived ? "\n已抵达落点 · 请确认目标已收集"
                                                        : "\n按弧线经过悬空目标，再落到平台";
            else text += "\n接近目标触及位置 · 请在游戏中确认收集";
        }
        if (route->mechanisms_pending)
            text = "已找到参考路线 · 部分机关待确认\n橙色虚线路段暂不保证通行";
        else if(std::any_of(route->segments.begin(),route->segments.end(),[](const auto &s){return s.manual_puzzle;}))
            text += "\n紫色路段需要解谜 · 前置条件已满足";
        if (route->selected >= 0 && navigation_target.unresolved_height()) {
            auto c = route->candidates[route->selected];
            char b[128];
            auto name = std::string("候选层 ") + std::to_string(route->selected + 1);
            if (scene.metadata.contains("tier_names"))
                name = scene.metadata.at("tier_names").value(std::to_string(c.tier), name);
            std::snprintf(b, sizeof(b), " · 高 %.1fm\nAlt + / − 切换目标层", c.point.y);
            text += "\n" + name + b;
        }
        if (next_action) {
            if (route->status == Status::approach_only)
                text += "\n后半程动作（前半程未接通） · ";
            else if (approach_distance > 1.5f) {
                char distance[48];
                std::snprintf(distance, sizeof(distance), " · 约 %.0f 米", approach_distance);
                text += std::string("\n沿路线前往") + entry_name + distance + "\n到点后 · ";
            } else
                text += "\n在标示点 · ";
            if (next_action->sprint)
                text += "冲刺 ";
            const auto device_state = availability(next_action->device);
            if (activating) {
                if (next_action->manual_puzzle && !next_action->state_pending)
                    text += next_action->manual_transport ? "操作按钮呼叫平台，登台后乘坐到对岸" :
                        next_action->manual_action=="complete-drawing-and-exit-scroll"
                        ? "完成绘制并退出画卷，再沿紫色通路继续" : "完成这里的解谜，再沿紫色通路继续";
                else if (device_state == mechanisms::Availability::open)
                    text += "机关已开启 · 正在更新路线";
                else if (device_state == mechanisms::Availability::closed)
                    text += "操作开关开启机关\n确认机关实际开启后继续";
                else if (device_state == mechanisms::Availability::blocked)
                    text += "机关暂不可用 · 等待重新规划";
                else
                    text += "机关状态未知 · 等待确认后继续";
            } else if (next_action->action == navigation::Action::bridge) {
                text += is_puzzle(next_action->device) ? "解谜通路" : "彩虹桥";
                if (device_state == mechanisms::Availability::open)
                    text += " · 已开启";
                else if (device_state == mechanisms::Availability::closed)
                    text += " · 未开启，请先操作开关";
                else if (device_state == mechanisms::Availability::blocked)
                    text += " · 当前不可用";
                else
                    text += " · 状态未知";
            } else
                text += navigation::action_name(next_action->action);
            if (next_action->action == navigation::Action::drop) {
                char drop[80];
                std::snprintf(drop, sizeof(drop), " %.0fm · 落地安全待确认",
                              next_action->a.y - next_action->b.y);
                text += drop;
            }
        }
    }
    auto *font = ImGui::GetFont();
    float wrap = std::max(40.f, std::min(340.f, r.w - 20));
    auto size = font->CalcTextSizeA(12, wrap, wrap, text.c_str());
    ImVec2 pos{r.x + r.w - size.x - 8, r.w > 320 ? r.y + r.h - size.y - 8 : r.y + 43};
    draw->AddRectFilled({pos.x - 4, pos.y - 3}, {pos.x + size.x + 4, pos.y + size.y + 3}, shadow, 4);
    draw->AddText(font, 12, pos, route && route->status == Status::ready ? cyan : amber, text.c_str(),
                  nullptr, wrap);
}
} // namespace endfield_map::presentation
