#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <memory>
#include <string>
#include "sample_state.hpp"

namespace endfield_map {

// Metadata is resolved by name in the loaded game's IL2CPP runtime. No managed
// objects survive a sample. Connect before installing the frame callback, then
// call sample only on the Unity main thread after the original callback returns.
class Reader {
public:
    Reader();
    ~Reader();
    Reader(const Reader&) = delete;
    Reader& operator=(const Reader&) = delete;

    // Failure is retryable while the game is initializing. The caller must not
    // call connect concurrently with sample or replace an already installed hook.
    bool connect(HMODULE game_assembly);

    // UnitySynchronizationContext.ExecuteTasks, verified static void with zero
    // managed arguments. Native signature: void (*)(const void* method_info).
    void* frame_callback() const;

    // A v1 packet with 29 fields. Phase is UnityUpdate, not Lua TailTick.
    // Missing optional scene/tier/main-HUD metadata is encoded as '-'.
    std::string sample();
    SampleState sample_state();
    std::string last_error() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
