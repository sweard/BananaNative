#pragma once
#include <stdint.h>

// Use the single 1080p Performance graph only for a full 16:9 temporal
// target below 1080p. Larger targets and Ultra Performance inputs keep
// their existing graph. The launcher opts in only for phone mode.
static inline int vka_fsr4_promote(uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh) {
    return ow < 1920 && ow * 9 == oh * 16 && iw <= ow && ih <= oh &&
           iw * 5 > 1920 * 2 && ih * 5 > 1080 * 2;
}

typedef struct { uint64_t serial, frame; uint32_t writes; } vka_sr_pair;

// Only promote full 16:9 upscales that fit the selected output. A larger guest target stays intact.
static inline int vka_gsr2_promote(int height, uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh) {
    // Handheld can round the input height to a multiple of four (792x444).
    // Allow at most two lines of rounding for 720p to 1080p, never for the target.
    int rounded = height == 1080 && oh == 720 && !(iw % 4) && !(ih % 4) &&
                  iw * 9 <= ih * 16 + 32 && ih * 16 <= iw * 9 + 32;
    return (height == 1080 || height == 1440) && iw && ih && iw <= ow && ih <= oh &&
           (iw * 9 == ih * 16 || rounded) && ow * 9 == oh * 16 && oh < (uint32_t)height;
}

// Both temporal paths reuse a work image. A later evaluation, a new frame, or any write
// to the guest temporal texture invalidates its higher-resolution RGB.
static inline int vka_sr_matches(vka_sr_pair pair, uint64_t serial, uint64_t frame, uint32_t writes, uint32_t w, uint32_t h) {
    return serial && serial == pair.serial && frame == pair.frame && writes == pair.writes &&
           w >= 1920 && h >= 1080 && w * 9 == h * 16;
}
