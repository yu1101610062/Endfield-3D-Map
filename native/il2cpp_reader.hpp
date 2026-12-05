#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include "sample_state.hpp"
#include "mechanisms/reader_types.hpp"
#include "navigation_chunks.hpp"

namespace endfield_map {

// Metadata is resolved by name in the loaded game's IL2CPP runtime. No managed
// objects survive a sample. Connect before installing the frame callback, then
// call sample_state only on the Unity main thread after the callback returns.
class Reader {
public:
    Reader();
    ~Reader();
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;

    // Failure is retryable while the game is initializing. The caller must not
    // call connect concurrently with sampling or replace an installed hook.
    bool connect(HMODULE game_assembly);

    // UnitySynchronizationContext.ExecuteTasks, verified static void with zero
    // managed arguments. Native signature: void (*)(const void* method_info).
    void* frame_callback() const;

    // Native snapshot; unavailable optional state remains explicitly unknown.
    SampleState sample_state();
    // Unity main thread only. Reads a bounded request prefix, never creates or
    // activates entities. The caller advances its cursor by the returned count.
    // Loaded entities include bounded raw interaction-site candidates. Verified
    // trigger geometry alone does not establish a reachable operation stance.
    std::vector<mechanisms::Observation> read_mechanisms(std::span<const mechanisms::Request>,
                                                       std::size_t max_records = 8);
    // Main-character body/feet mapping, independent of nearby loaded devices.
    // A zero-id observation is diagnostic context, never a mechanism state.
    mechanisms::Observation read_player_interaction_origin();
    // Unity main thread only. The caller deduplicates authored map/key pairs;
    // missing or unsynchronized variables remain unknown, with explicit source.
    std::vector<mechanisms::MapVarObservation> read_map_vars(
        std::span<const mechanisms::MapVarRequest>, std::size_t max_records = 8);
    // Authored dynamic-resource roots. Read-only, bounded Unity-thread sampling;
    // unloaded or unregistered roots remain unknown rather than being disabled.
    std::vector<mechanisms::ResourceObservation> read_resources(
        std::span<const mechanisms::ResourceRequest>, std::size_t max_records = 8);
    // Authored navigation tile protocols, including currently unloaded tiles.
    // The game computes its own scene/stronghold/POI selector; this getter does
    // not load a tile or modify state. Empty protocol means the base asset.
    std::vector<navchunks::Observation> read_navigation_chunks(
        std::span<const navchunks::Request>, std::size_t max_records = 16);
    CameraAxes camera_axes();
    std::string last_error() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
