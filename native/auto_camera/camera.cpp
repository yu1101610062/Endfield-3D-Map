#include "camera.hpp"
#include <numbers>

namespace endfield_map::auto_camera {
using namespace presentation;
namespace {
constexpr float two_pi = 2 * std::numbers::pi_v<float>;
float yaw_distance(float a, float b) {
    return std::abs(std::remainder(a - b, two_pi));
}
struct Candidate {
    Shot shot;
    float score, ground_visibility;
};
struct Framing {
    float margin, radius, max_zoom;
};
Candidate measure(const Terrain &terrain, const std::vector<Focus> &focus,
                  const std::vector<Point> &level_gaps, Point player, Viewport view, Shot angle,
                  Framing frame, Shot current) {
    auto basis = iso_basis(orientation(angle));
    std::vector<std::array<float, 2>> projection;
    projection.reserve(focus.size());
    float ex = frame.margin, ey = frame.margin * .72f;
    float visibility = 0, length_readable = 0, weights = 0, ground_seen = 0;
    for (auto &f : focus) {
        auto d = sub(f.point, player);
        float x = dot(d, basis.right), y = dot(d, basis.up);
        projection.push_back({x, y});
        // Distant paths still help choose the viewing angle. Only their direction within the
        // local framing radius influences zoom, so a far exit cannot undo close-up at a junction.
        float distance = length(d);
        float extent = std::min(1.f, frame.radius / std::max(1.f, distance));
        ex = std::max(ex, std::abs(x) * extent);
        ey = std::max(ey, std::abs(y) * extent);
        float seen = terrain.visible(f.point, basis.forward) ? 1.f : 0.f;
        if (projection.size() == 1)
            ground_seen = seen;
        visibility += seen * f.weight;
        length_readable += f.weight * std::min(1.f, std::hypot(x, y) / std::max(1.f, distance));
        weights += f.weight;
    }
    // With the player at the centre this is the largest zoom that fits both axes and padding.
    float fit = std::min(view.width * .42f / ex, view.height * .39f / ey);
    angle.zoom = std::clamp(fit / view.density, min_orbit_zoom, frame.max_zoom);
    float pixel_scale = angle.zoom * view.density;
    float separation = 0, pairs = 0;
    for (size_t i = 0; i < focus.size(); ++i) {
        for (size_t j = 0; j < i; ++j) {
            auto d = sub(focus[i].point, focus[j].point);
            float distance = length(d);
            if (distance < 5)
                continue;
            float pixels = pixel_scale * std::hypot(projection[i][0] - projection[j][0],
                                                    projection[i][1] - projection[j][1]);
            // A crossing on different levels needs more screen separation than two points on one road.
            float weight = (std::abs(d.y) > 3 ? 2.f : 1.f) * focus[i].weight * focus[j].weight;
            separation += weight * std::min(1.f, pixels / std::min(28.f, distance * 1.3f));
            pairs += weight;
        }
    }
    float score = .24f * ground_seen + .45f * visibility / weights + .14f * length_readable / weights +
                  .17f * (pairs > 0 ? separation / pairs : 1.f);
    // A visible bridge can still appear to be joined to the road underneath. Compare the
    // projected gaps without adding the other floor to the walkable routes or enlarging the framing.
    float overlap = 0;
    for (auto d : level_gaps) {
        float pixels = pixel_scale * std::hypot(dot(d, basis.right), dot(d, basis.up));
        overlap += 1 - std::min(1.f, pixels / 18.f);
    }
    if (!level_gaps.empty())
        score -= .12f * overlap / static_cast<float>(level_gaps.size());
    score -= .16f * std::abs(angle.pitch - ground_normal) + .022f * yaw_distance(angle.yaw, current.yaw);
    return {angle, score, ground_seen};
}
} // namespace

Rect inset_rect(Rect model) {
    float pad = std::min(6.f, model.w * .02f);
    float w = std::min(model.w * .39f, model.h * .63f), h = std::min(model.h * .40f, w * .68f);
    return {model.x + model.w - pad - w, model.y + pad, w, h};
}
std::optional<View> detail_view(Rect inset, float overview_scale, Point player, CameraAxes axes,
                                DetailFrame frame) {
    Point right{axes.right[0], axes.right[1], axes.right[2]}, up{axes.up[0], axes.up[1], axes.up[2]};
    auto unit = [](Point p) { return std::abs(dot(p, p) - 1.f) < .015f; };
    if (!unit(right) || !unit(up) || std::abs(dot(right, up)) > .01f || inset.w <= 0 || inset.h <= 0)
        return {};
    right = mul(right, 1 / length(right));
    up = sub(up, mul(right, dot(right, up)));
    up = mul(up, 1 / length(up));
    Point eye{up.y * right.z - up.z * right.y, up.z * right.x - up.x * right.z,
              up.x * right.y - up.y * right.x};
    float scale = std::max(overview_scale * frame.min_ratio, inset.w / frame.world_width);
    return View{inset,
                {right, up, eye},
                player,
                scale,
                std::clamp(2 * inset.w / scale, 32.f, 120.f),
                frame.height_band};
}

void DetailFollow::track(View &view, Point feet, float seconds) {
    if (!initialized || length(sub(feet, last)) > 8)
        center = feet;
    // A short horizontal lag lets the dot move visibly in the direction of a strafe.
    // Altitude follows immediately so a drop never leaves the inset on the previous floor.
    center.y = feet.y;
    auto offset = mul(sub(center, feet), std::exp(-std::clamp(seconds, 0.f, .1f) / .21f));
    float limit = std::min({2.5f, view.rect.w * .10f / view.scale, view.rect.h * .12f / view.scale});
    center = add(feet, mul(offset, std::min(1.f, limit / std::max(.00001f, length(offset)))));
    view.center = center;
    last = feet;
    initialized = true;
}

Quaternion orientation(Shot shot) {
    auto pitch = [](float a) { return Quaternion{std::cos(a * .5f), std::sin(a * .5f), 0, 0}; };
    float half_yaw = (45 * rad - shot.yaw) * .5f;
    return multiply(multiply(pitch(shot.pitch), {std::cos(half_yaw), 0, std::sin(half_yaw), 0}),
                    pitch(-45 * rad));
}
Shot Pose::seed() const {
    auto f = iso_basis(orientation).forward;
    return {std::atan2(f.x, f.z), std::clamp(std::asin(std::clamp(f.y, -1.f, 1.f)), ground_low, air_high),
            zoom, detail};
}
Pose Pose::start(Quaternion manual, float zoom) {
    auto f = iso_basis(manual).forward;
    return {auto_camera::orientation({std::atan2(f.x, f.z), ground_normal, zoom}), zoom};
}
namespace {
Quaternion blend_rotation(Quaternion p, Quaternion q, float blend, float max_step) {
    float cosine = p.w * q.w + p.x * q.x + p.y * q.y + p.z * q.z;
    if (cosine < 0) {
        q = {-q.w, -q.x, -q.y, -q.z};
        cosine = -cosine;
    }
    float half_angle = std::acos(std::clamp(cosine, 0.f, 1.f));
    if (half_angle > .0001f) {
        float fraction = std::min(blend, max_step / (2 * half_angle));
        float a = std::sin((1 - fraction) * half_angle) / std::sin(half_angle);
        float b = std::sin(fraction * half_angle) / std::sin(half_angle);
        return normalized({a * p.w + b * q.w, a * p.x + b * q.x, a * p.y + b * q.y, a * p.z + b * q.z});
    }
    return q;
}
} // namespace
Orbit &Inspection::edit(Orbit automatic, Point player) {
    if (!held) {
        manual = display(automatic); // also permits grabbing the view again during its return
        held = true;
        moved = false;
        anchor = player;
    }
    return manual;
}
void Inspection::resume() {
    if (held) {
        held = false;
        elapsed = 0;
    }
}
void Inspection::advance(Point player, float seconds, bool editing) {
    // A slow walk or vertical drop counts even if it finishes while the mouse is still down.
    if (held) {
        moved = moved || length(sub(player, anchor)) >= .30f;
        if (moved && !editing)
            resume();
    }
    if (!held)
        elapsed = std::min(return_seconds, elapsed + std::max(0.f, seconds));
}
Orbit Inspection::display(Orbit automatic) const {
    if (held)
        return manual;
    if (elapsed >= return_seconds)
        return automatic;
    float t = elapsed / return_seconds;
    t = t * t * (3 - 2 * t);
    automatic.center = add(manual.center, mul(sub(automatic.center, manual.center), t));
    automatic.zoom = manual.zoom * std::pow(automatic.zoom / manual.zoom, t);
    automatic.orientation =
        blend_rotation(manual.orientation, automatic.orientation, t, std::numbers::pi_v<float>);
    return automatic;
}
void Pose::approach(std::optional<Shot> solved, float seconds) {
    Shot goal = solved.value_or(seed());
    float dt = std::clamp(seconds, 0.f, .1f), blend = 1 - std::exp(-3.f * dt), max_step = 55 * rad * dt;
    detail.world_width = std::lerp(detail.world_width, goal.detail.world_width, blend);
    detail.height_band = std::lerp(detail.height_band, goal.detail.height_band, blend);
    detail.min_ratio = std::lerp(detail.min_ratio, goal.detail.min_ratio, blend);
    auto basis = iso_basis(orientation);
    if (std::abs(basis.right.y) < .0001f && basis.up.y > .001f) {
        // During automatic turns the map's vertical axis stays vertical in the image.
        float yaw = std::atan2(basis.forward.x, basis.forward.z);
        float pitch = std::asin(std::clamp(basis.forward.y, -1.f, 1.f));
        float dy = std::remainder(goal.yaw - yaw, two_pi), dp = goal.pitch - pitch;
        float step = std::min(blend, max_step / std::max(.00001f, std::hypot(dy, dp)));
        orientation = auto_camera::orientation({yaw + dy * step, pitch + dp * step, goal.zoom});
    } else {
        // A free manual orbit may start rolled or inverted. Recover without a cut.
        orientation = blend_rotation(orientation, auto_camera::orientation(goal), blend, max_step);
    }
    float delta = std::log(goal.zoom / zoom);
    zoom *= std::exp(std::clamp(delta * blend, -.85f * dt, .85f * dt));
}

Shot Planner::update(const Terrain &terrain, Point player, double time, Viewport view) {
    if (view.width <= 0 || view.height <= 0 || view.density <= 0 || !std::isfinite(time))
        return target;
    auto delta = sub(player, last_player);
    float dt = float(time - last_time);
    bool discontinuity = !initialized || dt < 0 || dt > .8f ||
                         std::hypot(delta.x, delta.z) > 5.f + 45.f * dt ||
                         std::abs(delta.y) > 6.f + 85.f * dt;
    bool was_air = in_air;
    if (discontinuity) {
        *this = Planner(target);
        initialized = true;
        support = terrain.below(player, .65f, 1.55f);
        in_air = !support;
    } else if (dt > 0) {
        auto measured = mul(delta, 1 / dt);
        velocity = add(velocity, mul(sub(measured, velocity), 1 - std::exp(-dt * 7.f)));
        auto hit = terrain.below(player, .65f, 1.55f);
        if (!in_air) {
            float step_height = .85f + 1.6f * std::hypot(delta.x, delta.z);
            if (hit && std::abs(hit.point.y - support.point.y) <= step_height) {
                support = hit;
                lost_since = -1;
            } else {
                if (lost_since < 0)
                    lost_since = time;
                if (time - lost_since >= .075) {
                    in_air = true;
                    takeoff = support;
                    support = {};
                }
            }
        } else {
            // Touching a floor for one descending sample can mean passing it on the way down.
            float ground_speed_limit = 2.7f + .7f * std::hypot(measured.x, measured.z);
            if (hit && std::abs(measured.y) <= ground_speed_limit) {
                if (contact_since < 0)
                    contact_since = time;
                if (time - contact_since >= .11) {
                    support = hit;
                    in_air = false;
                    takeoff = predicted = {};
                    lost_since = contact_since = -1;
                }
            } else
                contact_since = -1;
        }
    }
    last_time = time;
    last_player = player;
    target.pitch = std::clamp(target.pitch, in_air ? air_low : ground_low, in_air ? air_high : ground_high);
    float speed = std::hypot(velocity.x, velocity.z);
    bool transition = was_air != in_air || discontinuity;
    bool moved = length(sub(player, evaluated_player)) > .55f || std::abs(speed - evaluated_speed) > .65f;
    if (!evaluated || transition || view != evaluated_view ||
        (time - last_evaluation >= .22 && (moved || pending || in_air))) {
        evaluate(terrain, player, time, view, transition);
        last_evaluation = time;
        evaluated_view = view;
        evaluated_player = player;
        evaluated_speed = speed;
        evaluated = true;
    }
    return target;
}

void Planner::evaluate(const Terrain &terrain, Point player, double time, Viewport view, bool transition) {
    float speed = std::hypot(velocity.x, velocity.z);
    float radius = std::clamp(42.f + speed * 3.5f, 42.f, 86.f);
    std::vector<Focus> focus;
    std::vector<Point> level_gaps;
    float pace = std::min(speed, 13.f);
    Framing frame{34.f + 2.9f * pace, std::numeric_limits<float>::infinity(), max_orbit_zoom};
    DetailFrame detail_frame{52.f + pace, 23.f, 1.65f};
    if (in_air) {
        predicted = terrain.landing(player, velocity);
        if (!predicted)
            predicted = terrain.below(player, 0, 80);
        focus.push_back({player, 2});
        if (takeoff && length(sub(takeoff.point, player)) < 95)
            focus.push_back({takeoff.point, 1});
        if (predicted)
            focus.push_back({predicted.point, 2});
        if (focus.size() < 2) {
            target.detail = detail_frame;
            return;
        }
    } else {
        auto local = terrain.around(support, radius, velocity);
        focus.push_back({support.point, 3});
        focus.insert(focus.end(), local.focus.begin(), local.focus.end());
        level_gaps = std::move(local.level_gaps);
        float detail = local.complexity;
        frame.margin = std::lerp(58.f + 2.8f * pace, 39.f + 1.45f * pace, detail);
        frame.radius = std::lerp(radius, 36.f + pace, detail);
        frame.max_zoom = std::lerp(2.9f, 4.f, detail);
        float band = 14;
        if (auto layer = terrain.adjacent_level(support.point))
            band = std::clamp(.7f * std::abs(layer.point.y - support.point.y), 3.f, 14.f);
        detail_frame = {std::lerp(55.f + 1.3f * pace, 18.f + .32f * pace, detail), band,
                        std::lerp(1.6f, 2.4f, detail)};
    }
    auto current = measure(terrain, focus, level_gaps, player, view, target, frame, target);
    auto best = current;
    auto pitches =
        in_air ? std::array{air_low, 27 * rad, air_high} : std::array{ground_low, ground_normal, ground_high};
    auto try_yaw = [&](float yaw) {
        for (float pitch : pitches) {
            Shot s{yaw, pitch, 1};
            auto c = measure(terrain, focus, level_gaps, player, view, s, frame, target);
            if (c.score > best.score)
                best = c;
        }
    };
    for (int azimuth = 0; azimuth < 12; ++azimuth)
        try_yaw((15.f + 30.f * azimuth) * rad);
    // Short hops and marginal improvements should not change the player's frame of reference.
    bool urgent = current.ground_visibility == 0 && best.ground_visibility > 0;
    if (best.score > current.score + (urgent ? .015f : .046f)) {
        if (!pending || yaw_distance(pending->yaw, best.shot.yaw) > .01f ||
            std::abs(pending->pitch - best.shot.pitch) > .01f) {
            pending = best.shot;
            pending_since = time;
        }
        double confirmation = urgent ? .18 : (in_air ? .75 : .48);
        if (!evaluated || ((!in_air || !transition) && time - pending_since >= confirmation &&
                           time - last_turn >= (urgent ? .3 : 1.1))) {
            current = best;
            last_turn = time;
            pending.reset();
        }
    } else
        pending.reset();
    if (in_air && evaluated)
        current.shot.zoom = std::min(current.shot.zoom, target.zoom);
    if (std::abs(std::log(current.shot.zoom / target.zoom)) < .045f)
        current.shot.zoom = target.zoom;
    target = current.shot;
    target.detail = detail_frame;
}
} // namespace endfield_map::auto_camera
