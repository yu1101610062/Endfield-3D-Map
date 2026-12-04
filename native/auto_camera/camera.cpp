#include "camera.hpp"
#include <numbers>

namespace endfield_map::auto_camera {
using namespace presentation;
namespace {
constexpr float two_pi = 2 * std::numbers::pi_v<float>;
float yaw_distance(float a, float b) {
    return std::abs(std::remainder(a - b, two_pi));
}
float reference_scale(Rect inset, float radius) {
    return .37f * std::min(inset.w, inset.h) / radius;
}
struct Candidate {
    Shot shot;
    float score, ground_visibility, nearby_fraction, visible_fraction;
    bool nearby_visible() const {
        return nearby_fraction >= .25f;
    }
};
struct Framing {
    float margin, radius, max_zoom;
    float crowding = 0;
};
float fit_zoom(Viewport view, float ex, float ey, float limit) {
    float fit = std::min(view.width * .42f / ex, view.height * .39f / ey);
    return std::clamp(fit / view.density, min_orbit_zoom, limit);
}
Candidate measure(const Terrain &terrain, const std::vector<Focus> &focus,
                  const std::vector<LayerSample> &layers, Point player, Viewport view, Shot angle,
                  Framing frame, Shot current) {
    auto basis = iso_basis(orientation(angle));
    std::vector<std::array<float, 2>> projection;
    projection.reserve(focus.size());
    float ex = frame.margin, ey = frame.margin * .72f;
    float visibility = 0, length_readable = 0, weights = 0, ground_seen = 0;
    float near_weight = 0, near_seen = 0;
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
        else if (distance <= 24) {
            near_weight += f.weight;
            near_seen += seen * f.weight;
        }
        visibility += seen * f.weight;
        length_readable += f.weight * std::min(1.f, std::hypot(x, y) / std::max(1.f, distance));
        weights += f.weight;
    }
    // With the player at the centre this is the largest zoom that fits both axes and padding.
    angle.zoom = fit_zoom(view, ex, ey, frame.max_zoom);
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
    // The vertical gap alone barely changes with yaw. Check where the other deck
    // actually projects relative to the player and nearby walkable paths.
    float overlap = 0, worst = 0;
    for (auto &layer : layers) {
        auto d = sub(layer.other, player);
        float x = dot(d, basis.right), y = dot(d, basis.up);
        float gap = std::abs(layer.other.y - layer.surface.y) * std::abs(basis.up.y);
        float nearest = 1.f;
        for (size_t i = 0; i < projection.size(); ++i) {
            auto delta = sub(focus[i].point, player);
            if (dot(delta, delta) > 24 * 24)
                continue;
            float dx = x - projection[i][0], dy = y - projection[i][1];
            float pad = i == 0 ? 24.f : 15.f;
            nearest = std::min(nearest, (dx * dx + dy * dy) * pixel_scale * pixel_scale / (pad * pad));
        }
        overlap += 1 - std::min(1.f, gap * pixel_scale / 18.f);
        worst = std::max(worst, 1 - nearest);
    }
    if (!layers.empty())
        score -= .12f * overlap / static_cast<float>(layers.size()) + .11f * frame.crowding * worst;
    if (near_weight > 0)
        score += .14f * frame.crowding * near_seen / near_weight;
    score -= .16f * std::abs(angle.pitch - ground_normal) + .022f * yaw_distance(angle.yaw, current.yaw);
    return {angle, score, ground_seen, near_weight > 0 ? near_seen / near_weight : 1.f, visibility / weights};
}

// Pose::approach follows the shortest yaw arc and blends pitch along it.
// Prefer a turn that reveals the feet early and keeps them in view.
float turn_cost(const Terrain &terrain, Point feet, Shot from, Shot to) {
    float dy = std::remainder(to.yaw - from.yaw, two_pi), dp = to.pitch - from.pitch;
    float angle = std::hypot(dy, dp);
    if (angle < 5 * rad)
        return 0;
    float blocked = 0;
    for (float t : {.25f, .5f, .75f}) {
        Shot at{from.yaw + dy * t, from.pitch + dp * t, 1};
        if (!terrain.visible(feet, iso_basis(orientation(at)).forward))
            blocked += 1;
    }
    return std::min(1.f, angle / (95 * rad)) * (.025f + .045f * blocked);
}
} // namespace

float initial_zoom(Viewport view) {
    // Show the local neighbourhood while the worker builds the spatial index.
    return fit_zoom(view, 44.f, 44.f * .72f, 4.f);
}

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
    // Leave room for real landings on either side of a shaft, even at a low
    // game pitch. A world-space radius avoids zooming on every game-camera turn.
    if (frame.reference_radius > 0)
        scale = std::max(overview_scale * min_detail_ratio,
                         std::min(scale, reference_scale(inset, frame.reference_radius)));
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
    detail.reference_radius = std::lerp(detail.reference_radius, goal.detail.reference_radius, blend);
    detail.levels = solved ? goal.detail.levels : NearbyLevels{};
    detail.vertical_direction = solved ? goal.detail.vertical_direction : 0;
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

void Planner::VerticalTravel::observe(Point feet, double time) {
    // Compare independent time windows rather than frame-to-frame deltas.
    // A ballistic arc changes vertical speed considerably in each window.
    if (since < 0) {
        since = time;
        origin = feet;
        return;
    }
    float dt = float(time - since);
    if (dt < .18f)
        return;
    Point rate = mul(sub(feet, origin), 1 / dt);
    since = time;
    origin = feet;
    float speed = std::abs(rate.y);
    bool vertical = speed >= .65f && speed <= 15.f && std::hypot(rate.x, rate.z) < 3.2f;
    bool steady = rate.y * last_rate > 0 && std::abs(rate.y - last_rate) < .7f + speed * .12f;
    intervals = !vertical ? 0 : steady ? std::min(3, intervals + 1) : 1;
    last_rate = rate.y;
    direction = intervals >= 3 ? (rate.y > 0 ? 1 : -1) : 0;
}

Shot Planner::update(const Terrain &terrain, Point player, double time, Viewport view,
                     std::optional<Shot> displayed) {
    if (view.width <= 0 || view.height <= 0 || view.density <= 0 || !std::isfinite(time))
        return target;
    auto delta = sub(player, last_player);
    float dt = float(time - last_time);
    bool discontinuity = !initialized || dt < 0 || dt > .8f ||
                         std::hypot(delta.x, delta.z) > 5.f + 45.f * dt ||
                         std::abs(delta.y) > 6.f + 85.f * dt;
    bool was_air = in_air;
    int was_travelling = travel.direction;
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
            float ground_speed_limit =
                travel.direction ? .55f : 2.7f + .7f * std::hypot(measured.x, measured.z);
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
    if (in_air)
        travel.observe(player, time);
    else
        travel = {};
    if (was_air != in_air || discontinuity) {
        pending.reset();
        landing_anchor.reset();
        if (was_air && !in_air && !discontinuity)
            landing_anchor = player;
        // Stop chasing an old target across a drop. The automatic pose is
        // independent of the user's temporary inspection orbit.
        if (displayed && !discontinuity) {
            target.yaw = displayed->yaw;
            target.pitch = displayed->pitch;
        }
    }
    if (landing_anchor && length(sub(player, *landing_anchor)) >= 4)
        landing_anchor.reset();
    last_time = time;
    last_player = player;
    target.pitch = std::clamp(target.pitch, in_air ? air_low : ground_low, in_air ? air_high : ground_high);
    float speed = std::hypot(velocity.x, velocity.z);
    bool transition = was_air != in_air || discontinuity || was_travelling != travel.direction;
    bool moved = length(sub(player, evaluated_player)) > .55f || std::abs(speed - evaluated_speed) > .65f;
    if (!evaluated || transition || view != evaluated_view ||
        (time - last_evaluation >= .22 && (moved || pending || in_air))) {
        evaluate(terrain, player, time, view, transition, displayed.value_or(target));
        last_evaluation = time;
        evaluated_view = view;
        evaluated_player = player;
        evaluated_speed = speed;
        evaluated = true;
    }
    return target;
}

void Planner::evaluate(const Terrain &terrain, Point player, double time, Viewport view, bool transition,
                       Shot displayed) {
    float speed = std::hypot(velocity.x, velocity.z);
    float radius = std::clamp(42.f + speed * 3.5f, 42.f, 86.f);
    std::vector<Focus> focus;
    std::vector<LayerSample> layers;
    float pace = std::min(speed, 13.f);
    Framing frame{34.f + 2.9f * pace, std::numeric_limits<float>::infinity(), max_orbit_zoom};
    DetailFrame detail_frame{52.f + pace, 23.f, 1.65f};
    if (travel.direction) {
        if (transition) {
            target.yaw = displayed.yaw;
            target.pitch = std::clamp(displayed.pitch, air_low, air_high);
        }
        predicted = {};
        pending.reset();
        detail_frame.vertical_direction = travel.direction;
        detail_frame.levels = terrain.nearby_levels(player);
        float nearest = std::numeric_limits<float>::infinity();
        for (auto hit : {detail_frame.levels.above, detail_frame.levels.below}) {
            if (!hit)
                continue;
            auto d = sub(hit.point, player);
            float extent = length(d) + 2;
            nearest = std::min(nearest, extent);
            detail_frame.height_band = std::max(detail_frame.height_band, std::abs(d.y) + 4);
            detail_frame.reference_radius = std::max(detail_frame.reference_radius, extent);
        }
        // Keep close geometry readable when the other floor is much farther
        // away. Both heights remain available to the inset caption.
        detail_frame.reference_radius = std::min(detail_frame.reference_radius, nearest * 1.4f);
        if (detail_frame.reference_radius > 0) {
            // Widen the overview as needed rather than turning the inset into
            // a second, smaller overview. Do not pump zoom at every passing floor.
            auto inset = inset_rect({0, 0, view.width, view.height});
            float fit =
                reference_scale(inset, detail_frame.reference_radius) / (min_detail_ratio * view.density);
            target.zoom = std::max(min_orbit_zoom, std::min(fit, target.zoom));
        }
        target.detail = detail_frame;
        return;
    }
    bool ballistic = false;
    float vertical_interest = 0;
    if (in_air) {
        predicted = terrain.landing(player, velocity);
        ballistic = bool(predicted);
        if (!predicted)
            predicted = terrain.below(player, 0, 80);
        focus.push_back({player, 2});
        if (takeoff && length(sub(takeoff.point, player)) < 95)
            focus.push_back({takeoff.point, 1});
        if (predicted)
            focus.push_back({predicted.point, ballistic ? 2.f : .35f});
        if (focus.size() < 2) {
            target.detail = detail_frame;
            return;
        }
    } else {
        auto local = terrain.around(support, radius, velocity);
        focus.push_back({support.point, 3});
        focus.insert(focus.end(), local.focus.begin(), local.focus.end());
        layers = std::move(local.layers);
        float detail = local.complexity;
        // At running speed preserve the view down the road and over ledges.
        vertical_interest = local.vertical_interest * std::clamp((7.f - pace) / 4.f, 0.f, 1.f);
        frame.margin = std::lerp(58.f + 2.8f * pace, 39.f + 1.45f * pace, detail);
        frame.radius = std::lerp(radius, 36.f + pace, detail);
        frame.max_zoom = std::lerp(2.9f, 4.f, detail);
        frame.crowding = local.crowding;
        frame.margin = std::lerp(frame.margin, 28.f + 1.25f * pace, frame.crowding);
        frame.radius = std::lerp(frame.radius, 28.f + pace, frame.crowding);
        frame.max_zoom = std::lerp(frame.max_zoom, 5.4f, frame.crowding);
        float band = 14;
        if (auto layer = terrain.adjacent_level(support.point))
            band = std::clamp(.7f * std::abs(layer.point.y - support.point.y), 3.f, 14.f);
        detail_frame = {std::lerp(55.f + 1.3f * pace, 18.f + .32f * pace, detail), band,
                        std::lerp(1.6f, 2.4f, detail)};
        // The extra main-view zoom should not crop the inset a second time.
        detail_frame.min_ratio = std::lerp(detail_frame.min_ratio, 1.65f, frame.crowding);
    }
    auto current = measure(terrain, focus, layers, player, view, target, frame, target);
    bool keep = current.ground_visibility > 0 &&
                ((landing_anchor && current.nearby_visible()) ||
                 (in_air && (!ballistic || velocity.y >= 0 || current.nearby_visible())));
    current.score -= turn_cost(terrain, focus.front().point, displayed, current.shot);
    auto best = current;
    auto pitches =
        in_air ? std::array{air_low, 27 * rad, air_high} : std::array{ground_low, ground_normal, ground_high};
    auto try_yaw = [&](float yaw, const std::array<float, 3> &angles) {
        for (float pitch : angles) {
            Shot s{yaw, pitch, 1};
            auto c = measure(terrain, focus, layers, player, view, s, frame, target);
            c.score -= turn_cost(terrain, focus.front().point, displayed, s);
            if (landing_anchor) {
                // Reveal the landing with a pitch correction or a short turn
                // before considering a large change of heading.
                c.score -= .28f * yaw_distance(s.yaw, target.yaw);
                if (c.ground_visibility != best.ground_visibility) {
                    if (c.ground_visibility > best.ground_visibility)
                        best = c;
                    continue;
                }
            }
            if (c.score > best.score)
                best = c;
        }
    };
    if (!keep) {
        if (landing_anchor) {
            try_yaw(target.yaw, {target.pitch, std::max(target.pitch - 6 * rad, ground_low),
                                 std::min(target.pitch + 6 * rad, ground_high)});
            try_yaw(target.yaw, pitches);
            try_yaw(target.yaw - 5 * rad, pitches);
            try_yaw(target.yaw + 5 * rad, pitches);
        }
        for (int azimuth = 0; azimuth < 12; ++azimuth)
            try_yaw((15.f + 30.f * azimuth) * rad, pitches);
    }
    // Short hops and marginal improvements should not change the player's frame of reference.
    bool urgent = current.ground_visibility == 0 && best.ground_visibility > 0;
    bool change = (landing_anchor && urgent) || best.score > current.score + (urgent ? .015f : .046f);
    if (!in_air && !landing_anchor && current.ground_visibility) {
        // First choose a readable heading as before. A preference for a side
        // view may refine that pitch, but must never pay for a yaw change.
        const auto reference = change ? best : current;
        if (reference.ground_visibility && reference.nearby_visible() &&
            (vertical_interest > .25f || reference.shot.pitch < ground_normal)) {
            constexpr float profile = 18 * rad;
            auto weighted = [&](const Candidate &c) {
                float side = std::clamp((ground_normal - c.shot.pitch) / (ground_normal - profile), 0.f, 1.f);
                return c.score + .12f * vertical_interest * side;
            };
            best = reference;
            for (float pitch : {profile, 21 * rad, ground_normal}) {
                // Let a side view return to normal on open ground. Never
                // replace a useful shallower angle just to match a preset.
                if (std::abs(pitch - reference.shot.pitch) < .001f ||
                    (pitch > reference.shot.pitch && pitch != ground_normal) ||
                    (vertical_interest <= .25f && pitch != ground_normal))
                    continue;
                Shot s{reference.shot.yaw, pitch, 1};
                auto c = measure(terrain, focus, layers, player, view, s, frame, target);
                c.score -= turn_cost(terrain, focus.front().point, displayed, s);
                if (c.ground_visibility && c.nearby_fraction >= reference.nearby_fraction &&
                    c.visible_fraction >= reference.visible_fraction - .02f &&
                    c.score >= reference.score - .055f && weighted(c) > weighted(best) + .012f) {
                    best = c;
                    change = true;
                }
            }
        }
    }
    if (change) {
        if (!pending || yaw_distance(pending->yaw, best.shot.yaw) > .01f ||
            std::abs(pending->pitch - best.shot.pitch) > .01f) {
            pending = best.shot;
            pending_since = time;
        }
        double confirmation = urgent ? .18 : (in_air ? .75 : .48);
        if (!evaluated || (landing_anchor && urgent && transition) ||
            ((!in_air || !transition) && time - pending_since >= confirmation &&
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
