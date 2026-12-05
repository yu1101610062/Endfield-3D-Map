#include "progress.hpp"
#include <cstdio>
namespace endfield_map::navigation {
assets::Json progress_json(const Progress &p) {
    return {{"queries", p.queries},
            {"follow_updates", p.follow_updates},
            {"reason", p.reason},
            {"request", p.request},
            {"restarts", p.restarts},
            {"generation", p.generation},
            {"target_key", p.target.key},
            {"updated_ms", p.updated_ms},
            {"active", p.active},
            {"cancelled", p.cancelled},
            {"phase", p.phase},
            {"backend", p.backend},
            {"fallback", p.fallback},
            {"elapsed_ms", p.elapsed_ms},
            {"collision_ms", p.collision_ms},
            {"search_ms", p.search_ms},
            {"gpu_ms", p.gpu_ms},
            {"gpu_wait_ms", p.gpu_wait_ms},
            {"candidate_pairs", p.pairs},
            {"candidate_workers", p.candidate_workers},
            {"broadphase_passed", p.broadphase_passed},
            {"mechanism_searches", p.mechanism_searches},
            {"mechanism_labels", p.mechanism_labels},
            {"mechanism_transitions", p.mechanism_transitions},
            {"mechanism_state_limit", p.mechanism_state_limit},
            {"mechanism_transition_limit", p.mechanism_transition_limit},
            {"mechanism_reverse_checks", p.mechanism_reverse_checks},
            {"mechanism_limit", p.mechanism_limit},
            {"reference_search", p.reference_search},
            {"launches_done", p.launches_done},
            {"launches_total", p.launches_total},
            {"edges", p.edges},
            {"validated", p.validated},
            {"rejected", p.rejected},
            {"rays", p.rays},
            {"gpu_batches", p.gpu_batches}};
}
std::string progress_text(const Progress &p) {
    if (p.cancelled)
        return "已取消规划 · 重新追踪目标后开始";
    const char *phase = p.phase == "target"       ? "寻找悬空目标的接近位置"
                        : p.phase == "index"        ? "建立路网"
                        : p.phase == "index_collision" ? "整理地面碰撞"
                        : p.phase == "index_standing" ? "检查可站立位置"
                        : p.phase == "index_walk" ? "连接地面路径"
                        : p.phase == "index_supports" ? "连接楼梯与动态地面"
                        : p.phase == "index_devices" ? "连接机关路径"
                        : p.phase == "gpu_upload" ? "准备碰撞模型"
                        : p.phase == "collision"  ? "验证跳跃与落点"
                        : p.phase == "upper"      ? "搜索跨层通路"
                        : p.phase == "reverse"    ? "搜索候选路线"
                        : p.phase == "bridge_air" ? "连接机关与岸边"
                        : p.phase == "mechanisms" ? (p.reference_search ? "搜索待确认的参考路线" : "搜索机关条件与通路")
                                                  : "搜索可达连接";
    char text[256];
    if (p.phase == "mechanisms") {
        std::snprintf(text, sizeof(text), "%s · %.1f 秒\n条件状态 %llu / %llu · 连接检查 %llu / %llu\n小键盘 / 取消规划",
            phase, p.elapsed_ms / 1000, static_cast<unsigned long long>(p.mechanism_labels),
            static_cast<unsigned long long>(p.mechanism_state_limit),
            static_cast<unsigned long long>(p.mechanism_transitions),
            static_cast<unsigned long long>(p.mechanism_transition_limit));
        return text;
    }
    std::snprintf(text, sizeof(text), "%s · %.1f 秒 · 候选筛选 %zu 线程\n候选 %llu · 已验证 %llu · 排除 %llu\n小键盘 / 取消规划",
                  phase, p.elapsed_ms / 1000, p.candidate_workers, static_cast<unsigned long long>(p.pairs),
                  static_cast<unsigned long long>(p.validated), static_cast<unsigned long long>(p.rejected));
    return text;
}
} // namespace endfield_map::navigation
