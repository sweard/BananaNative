#pragma once
#include <stdint.h>

// Use the single 1080p Performance graph only for a full 16:9 temporal
// target below 1080p. Larger targets and Ultra Performance inputs keep
// their existing graph. The launcher opts in only for phone mode.
static inline int vka_fsr4_promote(uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh) {
    return ow < 1920 && ow * 9 == oh * 16 && iw <= ow && ih <= oh &&
           iw * 5 > 1920 * 2 && ih * 5 > 1080 * 2;
}

typedef struct { uint64_t serial, frame; uint32_t writes; } vka_fsr4_pair;

// Vela reuses one output. A later evaluation, a new frame, or any write
// to the guest temporal texture invalidates its higher-resolution RGB.
static inline int vka_fsr4_matches(vka_fsr4_pair pair, uint64_t serial, uint64_t frame, uint32_t writes, uint32_t w, uint32_t h) {
    return serial && serial == pair.serial && frame == pair.frame && writes == pair.writes &&
           w >= 1920 && h >= 1080 && w * 9 == h * 16;
}
