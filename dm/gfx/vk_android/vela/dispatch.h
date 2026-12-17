#pragma once
#include <stdint.h>

// Stable launcher / DM_VELA_DISPATCH IDs. SR always uses the four-thread context.
enum { VELA_AUTO = -1, VELA_SERIAL_4, VELA_CONCURRENT_4, VELA_CONCURRENT_2, VELA_SERIAL_2, VELA_DISPATCH_COUNT };
// A policy, never an index into the four physical configurations.
enum { VELA_ADAPTIVE = 4 };
static inline int vela_dispatch(int id) {
    return id >= 0 && id < VELA_DISPATCH_COUNT ? id : VELA_SERIAL_4;
}
// Resolve the policy before entering the bridge. Explicit plans always win.
static inline int vela_requested_plan(int id) {
    if (id == VELA_AUTO || id == VELA_ADAPTIVE) return VELA_CONCURRENT_2;
    return vela_dispatch(id);
}
static inline int vela_concurrent(int id) {
    return id == VELA_CONCURRENT_4 || id == VELA_CONCURRENT_2;
}
static inline int vela_fg_threads(int id) {
    return id == VELA_CONCURRENT_2 || id == VELA_SERIAL_2 ? 2 : 4;
}

// A successful dispatch with no midpoint because the input is still. Keep the
// existing C output layouts compatible with stages that predate idle detection.
enum { VELA_FG_IDLE = 2 };

// A window of up to 120 inputs. Only adjacent, non-idle pairs count towards
// the skip rate. A cut copies the current frame, without interpolation.
typedef struct {
    int active;
    unsigned inputs, pairs, generated, busy, cuts, errors, rejected, fg_calls, sr_calls;
    uint64_t overlaps;
    double pack_ms, fg_queue_ms, fg_ms, sr_queue_ms, sr_ms;
} VelaDispatchStats;
