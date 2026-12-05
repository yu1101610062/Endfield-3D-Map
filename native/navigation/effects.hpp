#pragma once
#include "assets/scene.hpp"

namespace endfield_map::navigation {
inline std::vector<assets::Connection> effect_connections(const std::vector<assets::EffectGeometry> &effects) {
    std::vector<assets::Connection> out;
    for (const auto &e:effects) {
        if (!e.id || !e.source_entity || !e.transform_verified || !e.geometry_verified ||
            !e.effect_binding_verified || !e.geometry_ready_verified || e.faces.empty()) continue;
        // Conditional navigation uses the same physical walk/jump/drop edges
        // as existing authored decks. No distance-based invented endpoint link.
        assets::Connection link;
        link.kind="bridge";link.source=e.id;link.deck=e.faces;
        if(e.evidence.value("future_prefab_collision_complete",false))link.deck_collision=e.collision;
        auto centre=[](const assets::NavigationFace &f) {
            assets::Point p{};
            for(unsigned i=0;i<f.count;++i){p.x+=f.points[i].x;p.y+=f.points[i].y;p.z+=f.points[i].z;}
            return assets::Point{p.x/f.count,p.y/f.count,p.z/f.count};
        };
        link.points={centre(e.faces.front()),centre(e.faces.back())};
        out.push_back(std::move(link));
    }
    return out;
}
} // namespace endfield_map::navigation
