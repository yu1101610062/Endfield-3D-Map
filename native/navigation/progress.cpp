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
                        : p.phase == "gpu_upload" ? "准备碰撞模型"
                        : p.phase == "collision"  ? "验证跳跃与落点"
                        : p.phase == "upper"      ? "搜索跨层通路"
                        : p.phase == "reverse"    ? "搜索候选路线"
                        : p.phase == "bridge_air" ? "连接机关与岸边"
                                                  : "搜索可达连接";
    char text[256];
    std::snprintf(text, sizeof(text), "%s · %.1f 秒\n候选 %llu · 已验证 %llu · 排除 %llu\n小键盘 / 取消规划",
                  phase, p.elapsed_ms / 1000, static_cast<unsigned long long>(p.pairs),
                  static_cast<unsigned long long>(p.validated), static_cast<unsigned long long>(p.rejected));
    return text;
}
} // namespace endfield_map::navigation
