#pragma once
#include <stdint.h>

#ifdef MAP_HOST_BUILD
#define MAP_HOST_API __declspec(dllexport)
#else
#define MAP_HOST_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Called by the game owner's integration. Return 1 on success, or 0 and set
 * the thread's Windows last-error code. Repeated Start/Stop are safe.
 * Stop before unloading the library or tearing down the game Lua state. */
MAP_HOST_API int MapHostStart(void);

/* packet points to exactly size readable bytes of a sampler v1 record.
 * The record is consumed synchronously; no pointer survives the call. */
MAP_HOST_API int MapHostPublish(const char* packet, uint32_t size);

// Service presentation recovery from the native host's worker thread.
MAP_HOST_API int MapHostMaintain(void);

MAP_HOST_API void MapHostStop(void);

#ifdef __cplusplus
}
#endif
#undef MAP_HOST_API
