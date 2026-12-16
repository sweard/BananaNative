#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

// One reviewed Monolith display layout per main build. The caller matches the
// build before passing its offsets and the writable, not yet relocated image.
typedef struct {
    const char *build;
    uint32_t table, scene, scale, check;
} monolith_display_t;

static inline int monolith_display_apply(const monolith_display_t *r, uint8_t *base, size_t size,
                                         uint64_t text_end, uint64_t ro, uint64_t data, unsigned w, unsigned h, int phone) {
    // The maximum window, console scales 1 and 2, and handheld scale 0.
    static const uint32_t original[] = {3840,2160, 3072,1728, 2560,1440, 1920,1080};
    if (w < 1920 || w > original[0] || h > original[1] || w * 9 != h * 16 ||
        text_end > ro || ro > r->table || (uint64_t)r->table + sizeof original > data || data > size ||
        (r->table & 3) || memcmp(base + r->table, original, sizeof original)) return 0;

    // The game's scene and temporal upscaler normally derive their sizes from
    // the active output. Keep the console reference dimensions for both when
    // fitting that output to a phone. Preset 7 checks for half of that same
    // reference (height first). Keep the checks and the dynamic scale factors.
    const uint32_t rw = original[2], rh = original[3];
    const struct { uint64_t off; uint32_t expected, replacement; } sites[] = {
        {r->scene,          0xb9402909, 0x52800009 | (rw << 5)}, // temporal base width in w9
        {r->scene + 12ull,  0xb9402d09, 0x52800009 | (rh << 5)},
        {r->scene + 24ull,  0xb9402909, 0x52800009 | (rw << 5)}, // scene base width in w9
        {r->scene + 36ull,  0xb9402d09, 0x52800009 | (rh << 5)},
        {r->scale,          0x2a0403f4, 0x52800014 | (rh << 5)}, // scale rounding uses h in w20, w in w21
        {r->scale + 4ull,   0x2a0303f5, 0x52800015 | (rw << 5)},
        {r->check,          0x6b48055f, 0x7100015f | ((rh / 2) << 10)}, // cmp w10, #height/2
        {r->check + 16ull,  0x6b4a057f, 0x7100017f | ((rw / 2) << 10)}, // cmp w11, #width/2
    };
    if (phone) {
        for (unsigned i = 0; i < sizeof sites / sizeof sites[0]; i++) {
            if ((sites[i].off & 3) || sites[i].off + 4 > text_end ||
                memcmp(base + sites[i].off, &sites[i].expected, 4)) return 0;
        }
        for (unsigned i = 0; i < sizeof sites / sizeof sites[0]; i++)
            memcpy(base + sites[i].off, &sites[i].replacement, 4);
    }
    const uint32_t out[] = {w, h};
    memcpy(base + r->table, out, sizeof out);
    if (phone) memcpy(base + r->table + sizeof out, out, sizeof out);
    return 1;
}
