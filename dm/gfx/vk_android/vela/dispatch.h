#pragma once
#include <stdint.h>

// Stable launcher / DM_VELA_DISPATCH IDs. SR always uses the four-thread context.
enum { VELA_SERIAL_4, VELA_CONCURRENT_4, VELA_CONCURRENT_2, VELA_SERIAL_2, VELA_DISPATCH_COUNT };
static inline int vela_dispatch(int id) {
    return id >= 0 && id < VELA_DISPATCH_COUNT ? id : VELA_SERIAL_4;
}
static inline int vela_concurrent(int id) {
    return id == VELA_CONCURRENT_4 || id == VELA_CONCURRENT_2;
}
static inline int vela_fg_threads(int id) {
    return id == VELA_CONCURRENT_2 || id == VELA_SERIAL_2 ? 2 : 4;
}

// A window of up to 120 inputs for one model and dispatch setting. Only adjacent
// pairs can produce a midpoint. A cut copies the current frame, without interpolation.
typedef struct {
    int active;
    unsigned inputs, pairs, generated, busy, cuts, errors, rejected, fg_calls, sr_calls;
    uint64_t overlaps;
    double pack_ms, fg_queue_ms, fg_ms, sr_queue_ms, sr_ms;
} VelaDispatchStats;
