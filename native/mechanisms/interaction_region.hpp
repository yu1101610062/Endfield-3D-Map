#pragma once
#include "interaction_types.hpp"
#include <algorithm>
#include <cmath>
#include <string_view>

namespace endfield_map::mechanisms {
// A conservative subset of a real trigger. Navigation supplies feet; the
// trigger tests the gameplay centre. Unknown direction/multi-trigger rules do
// not become unconstrained circles around an authored entity position.
struct InteractionRegion {
    InteractionVector center{}, half_size{};
    InteractionRotation rotation{0,0,0,1};
    float radius = 0, body_offset = 0;
    bool sphere = false;
    std::string identity;
    // World-space convex pieces of an authored polygon trigger. Their union
    // is clipped by the trigger's world AABB, including its body-centre height.
    std::vector<std::vector<InteractionVector>> polygons;
    bool operator==(const InteractionRegion &) const = default;
};
inline bool contains(const InteractionRegion &r, InteractionVector feet) {
    InteractionVector p{feet[0]-r.center[0], feet[1]+r.body_offset-r.center[1], feet[2]-r.center[2]};
    for (auto v : p) if (!std::isfinite(v)) return false;
    if (r.sphere) return r.radius > 0 && p[0]*p[0]+p[1]*p[1]+p[2]*p[2] <= r.radius*r.radius;
    if (!r.polygons.empty()) {
        for(int i=0;i<3;++i) if(std::abs(p[i])>r.half_size[i]) return false;
        for(const auto &polygon:r.polygons) {
            if(polygon.size()<3) continue;
            bool inside=false, boundary=false;
            for(size_t i=0,j=polygon.size()-1;i<polygon.size();j=i++) {
                const auto &a=polygon[j],&b=polygon[i];
                const double x=feet[0],z=feet[2];
                const double dx=double(b[0])-a[0],dz=double(b[2])-a[2];
                const double cross=dx*(z-a[2])-dz*(x-a[0]);
                const double along=(x-a[0])*dx+(z-a[2])*dz, length=dx*dx+dz*dz;
                if(length>0 && std::abs(cross)<=1e-6*std::sqrt(length) && along>=0 && along<=length)
                    boundary=true;
                if((a[2]>z)!=(b[2]>z) && x<double(a[0])+(z-a[2])*dx/dz) inside=!inside;
            }
            if(inside || boundary) return true;
        }
        return false;
    }
    // Inverse quaternion. Deliberately omit the extra player-radius allowance:
    // the body sample itself inside the box is a sufficient overlap witness.
    InteractionVector q{-r.rotation[0],-r.rotation[1],-r.rotation[2]};
    auto cross=[](auto a,auto b)->InteractionVector{return {a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]};};
    auto t=cross(q,p); for(auto &v:t)v*=2;
    auto u=cross(q,t);
    for(int i=0;i<3;++i) if(r.half_size[i]<=0 || std::abs(p[i]+r.rotation[3]*t[i]+u[i])>r.half_size[i]) return false;
    return true;
}
inline std::vector<InteractionRegion> interaction_regions(const InteractionSiteObservation &o, std::uint64_t now,
    std::string_view entry_method, std::string_view entry_component) {
    std::vector<InteractionRegion> out;
    if (entry_method.empty() || entry_component.empty() || o.truncated || !o.sampled_ms || now<o.sampled_ms || now-o.sampled_ms>6000 ||
        o.player_sample_is_main_character != true || !o.nav_origin_verified || !o.player_body_offset) return out;
    const auto offset=*o.player_body_offset;
    if(!std::all_of(offset.begin(),offset.end(),[](float x){return std::isfinite(x);}) ||
        std::abs(offset[0])>.1f || std::abs(offset[2])>.1f || std::abs(offset[1])>4) return out;
    for (const auto &c:o.candidates) {
        // Legacy observations only contain the exact delegate owner. New
        // multi-component observations must also name the component whose own
        // dictionary supplied that delegate; two same-named methods may differ.
        if((!c.requested_operation_component.empty() || !c.operation_component_type.empty()) &&
           (c.requested_operation_component!=entry_component || c.operation_component_type!=entry_component))continue;
        if (!c.sampled_ms || now<c.sampled_ms || now-c.sampled_ms>6000 ||
            !c.bound_to_trigger || !c.geometry_verified || !c.world_anchor || !c.world_rotation ||
            c.operation_kind!="button" || !c.action_bound_to_core || c.action_method!=entry_method || c.action_owner!=entry_component ||
            c.trigger_enabled!=true || c.component_enabled!=true || c.initialized!=true || c.started!=true ||
            c.released!=false || c.locked!=false || c.condition_succeeded!=true || c.interactive_direction_check!=false ||
            c.player_direction_check!=false || c.line_of_sight_required==true) continue;
        InteractionRegion r;
        r.center=*c.world_anchor; r.center[0]-=offset[0];r.center[2]-=offset[2];
        r.rotation=*c.world_rotation;
        r.body_offset=offset[1]; r.identity=c.identity;
        if(c.shape=="sphere" && c.world_radius && *c.world_radius>0 && *c.world_radius<=100) {
            r.sphere=true;r.radius=float(*c.world_radius);
        } else if(c.shape=="box" && c.world_size) {
            bool valid=true;
            for(int i=0;i<3;++i){r.half_size[i]=(*c.world_size)[i]*.5f;valid&=r.half_size[i]>0 && r.half_size[i]<=100;}
            if(!valid)continue;
        } else if(c.shape=="polyline" && c.world_bounds_min && c.world_bounds_max && !c.world_polygons.empty()) {
            bool valid=true;
            for(int i=0;i<3;++i) {
                r.center[i]=((*c.world_bounds_min)[i]+(*c.world_bounds_max)[i])*.5f;
                r.half_size[i]=((*c.world_bounds_max)[i]-(*c.world_bounds_min)[i])*.5f;
                valid&=std::isfinite(r.center[i]) && r.half_size[i]>0 && r.half_size[i]<=100;
            }
            if(!valid)continue;
            r.center[0]-=offset[0];r.center[2]-=offset[2];r.rotation={0,0,0,1};
            r.polygons=c.world_polygons;
            for(auto &poly:r.polygons) {
                valid&=poly.size()>=3 && poly.size()<=512;
                for(auto &p:poly) {
                    for(auto v:p) valid&=std::isfinite(v);
                    p[0]-=offset[0];p[2]-=offset[2];
                }
            }
            if(!valid)continue;
        } else continue;
        out.push_back(std::move(r));
    }
    return out;
}
} // namespace endfield_map::mechanisms
