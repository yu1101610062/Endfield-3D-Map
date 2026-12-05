#include "worker.hpp"
#include "follow.hpp"
#include "route_state.hpp"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif
namespace endfield_map::navigation {
Worker::~Worker() {
    stopping = true;
    wake.notify_one();
    if (background.joinable())
        background.join();
}
void Worker::reset() {
    std::lock_guard lock(mutex);
    ++epoch;
    latest.reset();
    result.reset();
    off_route_since = 0;
    support_retry_ms = 0;
    suppressed = false;
    channel->latest.store({});
    dirty = true;
    wake.notify_one();
}
void Worker::cancel_current() {
    std::lock_guard lock(mutex);
    ++epoch;
    suppressed = true;
    dirty = false;
    result.reset();
    Progress p;
    if (auto previous = channel->latest.load())
        p = *previous;
    p.active = false;
    p.cancelled = true;
    p.phase = "cancelled";
    p.request = epoch.load();
    p.updated_ms = GetTickCount64();
    channel->latest.store(std::make_shared<Progress>(std::move(p)));
    wake.notify_one();
}
std::shared_ptr<const Route> Worker::submit(std::shared_ptr<const Scene> scene, const SampleState &s,
                                            int offset,
                                            std::shared_ptr<const mechanisms::Snapshot> mechanisms) {
    std::lock_guard lock(mutex);
    const bool mechanisms_changed = !latest || bool(latest->mechanisms) != bool(mechanisms) ||
        (mechanisms && (latest->mechanisms->scene != mechanisms->scene ||
                        latest->mechanisms->generation != mechanisms->generation ||
                        latest->mechanisms->revision != mechanisms->revision ||
                        latest->mechanisms->stale != mechanisms->stale));
    const bool request_changed = !latest || latest->scene != scene ||
        latest->sample.generation != s.generation || !same_target(latest->sample.target, s.target) ||
        latest->offset != offset;
    // A phase can introduce a wall outside the route's standing-surface IDs.
    // Rebuild collision for a confirmed load-state change; temporary unread
    // samples keep the reference corridor and do not trigger repeated work.
    bool supports_changed=false;
    if (!request_changed && result && mechanisms_changed && mechanisms && scene &&
        !mechanisms->stale && !scene->supports.empty()) {
        std::map<std::uint64_t,mechanisms::Availability> after;
        for(const auto &d : mechanisms->devices) after[d.id]=d.availability;
        for(const auto &patch : scene->supports) {
            auto b=after.contains(patch.id)?after[patch.id]:mechanisms::Availability::unknown;
            const bool included=std::binary_search(result->active_supports.begin(),result->active_supports.end(),patch.id);
            if(b!=mechanisms::Availability::unknown && (b==mechanisms::Availability::open)!=included)
                supports_changed=true;
        }
    }
    // Polling an unrelated switch is not a new user navigation request. Keep
    // manual cancellation latched while retaining the newest observations for
    // a later explicit target/floor/scene change; preserve its cancelled UI.
    if (suppressed && !request_changed) {
        latest = Input{std::move(scene), s, offset, epoch.load(), std::move(mechanisms)};
        return {};
    }
    if (request_changed) {
        reason = !latest                                     ? "initial"
                 : latest->scene != scene                    ? "scene-resource-changed"
                 : latest->sample.generation != s.generation ? "scene-epoch-changed"
                 : latest->offset != offset                  ? "target-floor-changed"
                                                             : "target-changed";
        reason_device = 0;
        ++epoch;
        if (latest) ++restarts;
        suppressed = false;
        result.reset();
        off_route_since = 0;
        support_retry_ms = 0;
        channel->latest.store({});
    }
    const Point player{s.x, s.y, s.z};
    bool following = false, blocked = false;
    const bool corridor = result && (result->status == Status::ready || result->status == Status::arrived);
    if (!request_changed && corridor) {
        const float movement = std::hypot(s.x-result->origin.x, s.y-result->origin.y, s.z-result->origin.z);
        if (!mechanisms_changed && !result->updating && movement < .25f) {
            following = true;
            result_ms = s.received_ms;
        } else {
            auto current = std::make_shared<Route>(*result);
            if (mechanisms_changed)
                refresh_route_state(*current, mechanisms.get(), scene->id, s.generation);
            // Consume already traversed segments BEFORE testing device dependencies.
            // A bridge left behind must not invalidate the remaining walking route.
            if (auto advanced = follow_route(*current, player)) {
                following = true;
                current = std::move(advanced);
                ++follow_updates;
                off_route_since = 0;
                support_retry_ms = 0;
            } else {
                if (!off_route_since) off_route_since = s.received_ms;
                current->updating = true;
            }
            const auto checked = refresh_route_state(*current, mechanisms.get(), scene->id, s.generation);
            blocked = checked.availability == RouteAvailability::blocked || supports_changed;
            if (blocked) {
                current->updating = true;
                if (!running && !dirty && (!support_retry_ms || s.received_ms>=support_retry_ms)) {
                    reason = supports_changed ? "scene-support-changed" : "route-device-blocked";
                    reason_device = checked.device;
                    ++epoch; ++restarts;
                    dirty = true;
                }
            } else if (!following) {
                reason = "off-route";
                reason_device = 0;
            }
            // Missing/streamed-out state retains a clearly marked reference. Another
            // global search cannot make an unreadable getter readable; wait for it.
            result = std::move(current);
            result_ms = s.received_ms;
            if (auto previous = channel->latest.load()) {
                auto p = std::make_shared<Progress>(*previous);
                p->follow_updates = follow_updates;
                channel->latest.store(std::move(p));
            }
        }
    }
    const float displacement = result ? std::hypot(s.x-result->origin.x, s.y-result->origin.y,
                                                    s.z-result->origin.z) : INFINITY;
    const bool stationary = !request_changed && result && !result->updating &&
        result->status != Status::airborne && result->status != Status::unavailable &&
        result->status != Status::pending && displacement < .25f;
    const bool deviation_pending = off_route_since && s.received_ms >= off_route_since &&
                                   s.received_ms-off_route_since < 600;
    // No route yet: coalesce state observations into the running job. Do not
    // cancel costly indexing/search each time an unrelated device changes.
    const bool geometric_dead_end=result && result->error=="navigation-graph-disconnected";
    const bool support_retry_due=!support_retry_ms || s.received_ms>=support_retry_ms;
    const bool retry_state = mechanisms_changed && !corridor && !running &&
                             support_retry_due && (!geometric_dead_end || supports_changed);
    if (retry_state && !request_changed && s.target.status == TrackingStatus::tracked) {
        reason = "mechanism-state-retry";
        reason_device = 0;
    }
    if (request_changed || mechanisms_changed || dirty || s.received_ms != latest->sample.received_ms) {
        latest = Input{std::move(scene), s, offset, epoch.load(), std::move(mechanisms)};
        dirty = dirty || request_changed ||
            (!running && !blocked && support_retry_due &&
             (retry_state || (!following && !stationary && !deviation_pending)));
        if (stationary || following) result_ms = s.received_ms;
        if (!background.joinable()) background = std::thread(&Worker::run, this);
        if (dirty) wake.notify_one();
    }
    if (!result || s.received_ms < result_ms) return {};
    return result;
}

void Worker::run() {
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
    std::shared_ptr<const Scene> owner;
    std::unique_ptr<Planner> planner;
    for (;;) {
        Input input;
        {
            std::unique_lock lock(mutex);
            wake.wait(lock, [&] { return dirty || stopping; });
            if (stopping)
                return;
            if (!latest) {
                dirty = false;
                continue;
            }
            input = *latest;
            dirty = false;
            running = true;
            ++queries;
            if (input.sample.target.status == TrackingStatus::tracked) {
                auto history = assets::Json::array();
                if (auto previous = channel->history.load()) history = *previous;
                history.push_back({{"query",queries},{"time_ms",GetTickCount64()},
                    {"reason",reason},{"device",reason_device},{"request",input.epoch},
                    {"target",input.sample.target.key},{"scene",input.sample.scene},
                    {"player",{input.sample.x,input.sample.y,input.sample.z}},
                    {"mechanism_revision",input.mechanisms ? input.mechanisms->revision : 0}});
                if (history.size()>32) history.erase(history.begin());
                channel->history.store(std::make_shared<const assets::Json>(std::move(history)));
            }
        }
        auto cancelled = [&, e = input.epoch] { return stopping || epoch != e; };
        auto report = [&, request = input.epoch, target = input.sample.target,
                       generation = input.sample.generation](const Progress &value) {
            std::unique_lock lock(mutex);
            if (epoch != request || stopping)
                return;
            auto p = value;
            p.target = target;
            p.generation = generation;
            p.request = request;
            p.restarts = restarts;
            p.queries = queries;
            p.follow_updates = follow_updates;
            p.reason = reason;
            p.updated_ms = GetTickCount64();
            auto published = std::make_shared<Progress>(std::move(p));
            channel->latest.store(published);
            lock.unlock();
            // Observers run on the worker, outside its lock. They can safely
            // request cancellation or synchronise diagnostics with a phase.
            if (observer) observer(*published);
        };
        Route route;
        route.target = input.sample.target;
        route.origin = {input.sample.x, input.sample.y, input.sample.z};
        route.floor_selection = input.offset;
        try {
            if (!input.sample.valid || !input.scene)
                route.status = Status::unavailable;
            else if (input.sample.target.status == TrackingStatus::none)
                route.status = Status::none;
            else if (input.sample.target.status != TrackingStatus::tracked)
                route.status = input.sample.target.status == TrackingStatus::pending ? Status::pending
                                                                                     : Status::unavailable;
            else {
                if (owner != input.scene || !planner) {
                    owner = input.scene;
                    // Construction can be cancelled by a target/scene change or shutdown.
                    planner = std::make_unique<Planner>(*owner, cancelled, options, report);
                }
                // Refresh position after expensive indexing, retaining this target and epoch.
                {
                    std::lock_guard lock(mutex);
                    if (!latest || cancelled()) {
                        planner.reset();
                        running = false;
                        continue;
                    }
                    input = *latest;
                    dirty = false;
                }
                planner->set_cancel(cancelled);
                planner->set_progress(report);
                planner->set_mechanisms(input.mechanisms);
                route = planner->route({input.sample.x, input.sample.y, input.sample.z}, input.sample.target,
                                       input.offset);
            }
        } catch (const std::exception &e) {
            planner.reset();
            if (cancelled()) {
                std::lock_guard lock(mutex);
                running = false;
                continue;
            }
            route.status = Status::unavailable;
            route.error = e.what();
            Progress failure;
            failure.phase = "error";
            failure.fallback = e.what();
            report(failure);
        }
        {
            std::unique_lock lock(mutex);
            running = false;
            if (!cancelled()) {
                // Retain the outcome as well as the trigger. A fast retry must
                // not erase the duration and budget reason of an expensive job.
                if (auto previous=channel->history.load()) {
                    auto history=*previous;
                    for (auto &entry:history) if(entry.value("query",std::uint64_t{})==queries) {
                        entry["finished_ms"]=GetTickCount64();
                        entry["status"]=int(route.status);
                        entry["error"]=route.error;
                        entry["distance"]=route.distance;
                        if (auto progress=channel->latest.load(); progress && progress->request==input.epoch)
                            entry["planning"]=progress_json(*progress);
                        break;
                    }
                    channel->history.store(std::make_shared<const assets::Json>(std::move(history)));
                }
                const bool support_missing=route.status==Status::airborne ||
                    (route.status==Status::conditions_unconfirmed && route.error=="current-support-unconfirmed");
                support_retry_ms=support_missing?(latest?latest->sample.received_ms:input.sample.received_ms)+1000:0;
                if (latest && (route.status == Status::ready || route.status == Status::arrived)) {
                    const auto &s = latest->sample;
                    refresh_route_state(route, latest->mechanisms.get(), latest->scene->id, s.generation);
                    std::shared_ptr<Route> current;
                    if (auto advanced = follow_route(route, {s.x, s.y, s.z})) {
                        current = std::move(advanced);
                        dirty = false;
                        off_route_since = 0;
                    } else {
                        route.updating = true;
                        current = std::make_shared<Route>(std::move(route));
                        dirty = true;
                    }
                    const auto checked = refresh_route_state(*current, latest->mechanisms.get(),
                                                              latest->scene->id, s.generation);
                    if (checked.availability == RouteAvailability::blocked) {
                        // The query ran on an immutable older observation. Never
                        // publish its newly blocked device as a verified route.
                        current->updating = true;
                        dirty = true;
                        reason = "route-device-blocked-during-search";
                        reason_device = checked.device;
                        ++restarts;
                    }
                    result = std::move(current);
                } else if (support_missing && result && result->status==Status::ready) {
                    auto reference=std::make_shared<Route>(*result);
                    reference->updating=true;
                    reference->support_pending=true;
                    if(latest) refresh_route_state(*reference,latest->mechanisms.get(),latest->scene->id,
                                                   latest->sample.generation);
                    result=std::move(reference);
                    dirty=false;
                } else {
                    result = std::make_shared<Route>(std::move(route));
                    if (support_missing) dirty=false;
                    if (!support_missing && latest && input.mechanisms && latest->mechanisms &&
                        (input.mechanisms->revision != latest->mechanisms->revision ||
                         input.mechanisms->stale != latest->mechanisms->stale)) {
                        dirty = true;
                        reason = "mechanism-state-retry";
                        reason_device = 0;
                    }
                }
                // Publication is reconciled against the latest position and
                // corridor above, not distance from the original query start.
                result_ms = latest ? latest->sample.received_ms : input.sample.received_ms;
            }
            // Coalesce frequent position samples. A different target wakes immediately.
            wake.wait_for(lock, std::chrono::milliseconds(150), [&] { return cancelled(); });
            if (stopping)
                return;
        }
    }
}
} // namespace endfield_map::navigation
