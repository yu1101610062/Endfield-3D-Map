#include "follow.hpp"
#include "presentation/view.hpp"
namespace endfield_map::navigation {
namespace {
using presentation::add;
using presentation::dot;
using presentation::mul;
using presentation::sub;
float length(Point p) {
    return std::sqrt(dot(p, p));
}
struct Projection {
    Point point;
    float t, distance;
};
Projection project(Point p, Point a, Point b) {
    auto d = sub(b, a);
    float n = dot(d, d), t = n > 1e-8f ? std::clamp(dot(sub(p, a), d) / n, 0.f, 1.f) : 0;
    auto q = add(a, mul(d, t));
    return {q, t, length(sub(p, q))};
}
} // namespace
std::shared_ptr<Route> follow_route(const Route &route, Point player) {
    if (route.status != Status::ready && route.status != Status::arrived)
        return {};
    const auto barrier = std::find_if(route.segments.begin(), route.segments.end(),
                                      [](const auto &s) { return s.action == Action::activate; });
    const size_t barrier_index = size_t(barrier - route.segments.begin());
    auto armed=route.armed_transport;
    size_t follow_limit=barrier_index;
    if(barrier!=route.segments.end() && barrier->manual_transport) {
        if(length(sub(player,barrier->a))<=1.5f) armed=barrier->device;
        if(armed==barrier->device) {
            for(size_t i=barrier_index+1;i<route.segments.size();++i) {
                const auto &ride=route.segments[i];
                if(ride.action==Action::activate)break;
                if(ride.action!=Action::platform || ride.stops[0]<0 || ride.stops[1]<0 ||
                   std::find(ride.gates.begin(),ride.gates.end(),armed)==ride.gates.end())continue;
                follow_limit=i;
                const auto q=project(player,ride.a,ride.b);
                // Reaching the button only arms this instruction. Actual 3D
                // travel on its directed ride consumes it; nearby floors and
                // unrelated future corridors cannot acknowledge an operation.
                if(q.distance<=1.5f && q.t*length(sub(ride.b,ride.a))>2.f) {
                    auto continued=route;
                    continued.segments.erase(continued.segments.begin()+barrier_index);
                    continued.completed_transports.push_back(armed);
                    continued.armed_transport=0;
                    return follow_route(continued,player);
                }
                break;
            }
        }
    }
    bool final_started = route.final_transition_started;
    if (!final_started && route.endpoint == Endpoint::flight && !route.final_arc.empty() &&
        length(sub(player, route.final_arc.front())) > .8f) {
        for (const auto &p : route.final_arc)
            if (std::abs(p.y-route.final_arc.front().y) > .5f && length(sub(p,player)) < .75f) {
                final_started = true;
                break;
            }
    }
    if (barrier == route.segments.end() && length(sub(player, route.destination)) < 1.25f &&
        (route.endpoint != Endpoint::flight || final_started)) {
        auto out = std::make_shared<Route>(route);
        out->origin = player;
        out->status = Status::arrived;
        out->segments.clear();
        out->distance = 0;
        out->updating = false;
        out->support_pending = false;
        out->final_transition_started = final_started;
        return out;
    }
    float best = INFINITY;
    size_t selected = route.segments.size();
    Projection match{};
    for (size_t i = 0; i < route.segments.size(); ++i) {
        // Ordinary interactions still require an observed state change.
        // A locally armed transport may approach its corresponding ride.
        if (i > follow_limit)
            break;
        const auto &e = route.segments[i];
        auto q = project(player, e.a, e.b);
        // Tight vertical separation prevents snapping to a parallel lower deck.
        if (e.action == Action::walk && std::abs(player.y - q.point.y) > 1.1f)
            continue;
        if (q.distance < best && q.distance <= 2.0f) {
            best = q.distance;
            selected = i;
            match = q;
        }
    }
    // A jump follows an arc, and a lift/drop may move nonlinearly between its
    // endpoints. Retain the immediately upcoming transition while in its 3D
    // envelope; never use this relaxed rule to skip ahead to another floor.
    float approach = 0;
    for (size_t i = 0; i < route.segments.size(); ++i) {
        const auto &e = route.segments[i];
        if (e.action == Action::walk) {
            approach += length(sub(e.b, e.a));
            if (approach > 2)
                break;
            continue;
        }
        if (e.action == Action::jump || e.action == Action::drop || e.action == Action::lift ||
            e.action == Action::platform || e.action == Action::assisted) {
            Point flat = player, a = e.a, b = e.b;
            flat.y = a.y = b.y = 0;
            auto q = project(flat, a, b);
            if (q.distance <= 1.5f && player.y >= std::min(e.a.y, e.b.y) - 1.f &&
                player.y <= std::max(e.a.y, e.b.y) + 3.f &&
                (selected == route.segments.size() || selected < i)) {
                selected = i;
                match = {e.a, 0, 0};
            }
        }
        break;
    }
    if (selected == route.segments.size())
        return {};
    auto out = std::make_shared<Route>(route);
    out->origin = player;
    out->start_face = -1;
    out->updating = false;
    out->support_pending = false;
    out->final_transition_started = final_started;
    out->armed_transport=armed;
    out->segments.assign(route.segments.begin() + selected, route.segments.end());
    if (out->segments.front().action == Action::walk)
        out->segments.front().a = match.point;
    if(barrier!=route.segments.end() && barrier->manual_transport && selected>barrier_index)
        out->segments.insert(out->segments.begin(),*barrier);
    out->distance = 0;
    for (const auto &e : out->segments)
        out->distance += length(sub(e.b, e.a));
    return out;
}
} // namespace endfield_map::navigation
