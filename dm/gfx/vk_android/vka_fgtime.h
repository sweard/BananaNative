// The desired present time of an image (vka_present.c present_one, VK_GOOGLE_display_timing), free of Vulkan so the host test (dm/host/tests/t_android_fgtime.c)
// can check it. Each time is chained on the one before: the time before plus the image's period, never before now.
// With frame generation and the refresh grid on (DM_VK_FG_GRID, live, 1), the time sits on the panel's refreshes (the last actual present time from display timing)
// and at least one refresh ahead of now. The chain then goes on from that time by a whole number of refreshes, and the part of a refresh left over is kept for the
// next image: a period of 1.5 refreshes (60 fps on a 90 Hz panel) gives 2, 1, 2, 1... refreshes, 60 a second. Rounded and chained on its own, each image took 2:
// 45 a second. Without frame generation, or with DM_VK_FG_GRID=0, the time is the chained one, not moved
#ifndef VKA_FGTIME_H
#define VKA_FGTIME_H
#include <stdint.h>

// Game tickets go back to NVN unchanged. A generated slot normally has ID zero.
// For a trace only, place its ID in the half opposite nearby game tickets.
static inline uint32_t vkft_id(uint64_t ticket, uint64_t game, uint64_t seq) {
    if (ticket || !seq) return (uint32_t)ticket;
    uint32_t tag = ~(uint32_t)game & 0x80000000u;
    return tag | (1u + (uint32_t)(seq % 0x7fffffffu));
}

typedef struct { uint32_t id; uint64_t seq; int generated; } vkft_slot;

// A late result for a reused slot must not be attributed to its new occupant.
static inline uint64_t vkft_feedback(const vkft_slot *slot, uint32_t *id) {
    if (!slot->seq || slot->id != *id) return 0;
    if (slot->generated) *id = 0;
    return slot->seq;
}

// The query may wrap at the queue family's timestampValidBits.
static inline uint64_t vkft_ticks(uint64_t end, uint64_t begin, unsigned bits) {
    return (end - begin) & (UINT64_MAX >> (64 - bits));
}

// The time t moved to the nearest refresh of the grid through vsync (refresh apart); t at or before vsync, or no vsync, is not moved
static inline uint64_t vkft_snap(uint64_t t, uint64_t vsync, uint64_t refresh) {
    if (!vsync || !refresh || t <= vsync) return t;
    uint64_t d = (t - vsync) % refresh;
    return d < refresh / 2 ? t - d : t + (refresh - d);
}
// The desired time of the next image. *last: the time given to the image before (0: no chain, it starts from now); *frac: the part of a refresh carried from
// it (ns, signed, 0 when the chain starts). period: the image's period (with frame generation at least one refresh, the caller's clamp); refresh: the panel's
// refresh (not 0); vsync: the last actual present time (0: not known); first: the image is a game frame's first; pace_game: DM_LSFG_PACE_GAME; grid: DM_VK_FG_GRID.
// midpoint_lead is enabled only for the single generated image of a 2x pair.
static inline uint64_t vkft_next(uint64_t *last, int64_t *frac, uint64_t now, uint64_t period, uint64_t refresh, uint64_t vsync, int fg, int first, int pace_game, int grid, int midpoint_lead) {
    int on_grid = fg && grid;
    uint64_t want;
    if (!*last) { want = now; *frac = 0; }
    else if (on_grid) {
        int64_t x = (int64_t)period + *frac, r = (int64_t)refresh, k = (x + r / 2) / r;
        if (k < 1) k = 1;
        want = *last + (uint64_t)k * refresh; *frac = x - k * r;
    } else { want = *last + period; *frac = 0; }
    if (want < now) { want = now; *frac = 0; }
    // Limit how far the first image can run ahead. At 30 -> 60 on a 120 Hz grid, rounding the cap down can take a whole slot
    // away from the midpoint. Allow half a refresh of slack before snapping. Never push a chained target later to create lead.
    if (fg && first && *last && want > now + period && pace_game) {
        uint64_t limit = now + period;
        if (midpoint_lead && on_grid && vsync && refresh >= 1000000000 / 121 && refresh <= 1000000000 / 119 &&
            period >= 1000000000 / 61 && period <= 1000000000 / 59)
            limit += refresh / 2;
        if (limit < *last + refresh) limit = *last + refresh;
        if (limit < want) { want = limit; *frac = 0; }
    }
    if (on_grid) {
        want = vkft_snap(want, vsync, refresh);
        while (want < now + refresh) want += refresh;
    }
    *last = want;
    return want;
}
#endif
