// The desired present time of an image (vka_present.c present_one, VK_GOOGLE_display_timing), free of Vulkan so the host test (dm/host/tests/t_android_fgtime.c)
// can check it. Each time is chained on the one before: the time before plus the image's period, never before now.
// With frame generation and the refresh grid on (DM_VK_FG_GRID, live, 1), the time sits on the panel's refreshes (the last actual present time from display timing)
// and at least one refresh ahead of now. The chain then goes on from that time by a whole number of refreshes, and the part of a refresh left over is kept for the
// next image: a period of 1.5 refreshes (60 fps on a 90 Hz panel) gives 2, 1, 2, 1... refreshes, 60 a second. Rounded and chained on its own, each image took 2:
// 45 a second. Without frame generation, or with DM_VK_FG_GRID=0, the time is the chained one, not moved
#ifndef VKA_FGTIME_H
#define VKA_FGTIME_H
#include <stdint.h>

// FG2 can add at most one image per original. Measure only the game's
// submissions, starting with originals alone so FIFO waits from generated
// frames cannot make an already sufficient native rate look too low.
enum { VKFT_MEASURE, VKFT_PAUSE, VKFT_HISTORY_ONLY, VKFT_GENERATE };
typedef struct {
    int target, limit, frames, state;
    double start, last, fps, credit;
} vkft_rate;

static inline int vkft_fg2_step(vkft_rate *r, int target, int limit, double t, int reset) {
    if (target != 60 && target != 90 && target != 120) target = 0;
    double dt = t - r->last;
    if (reset || target != r->target || limit != r->limit || dt <= 0 || dt > 0.25) {
        *r = (vkft_rate){.target = target, .limit = limit, .start = t, .last = t};
        if (target) return VKFT_MEASURE;
    }
    r->last = t;
    if (!target) return r->state = VKFT_GENERATE;
    r->frames++;
    double elapsed = t - r->start;
    if (elapsed >= 0.4) {
        r->fps = r->frames / elapsed;
        r->start = t;
        r->frames = 0;
        // Allow nominal 59.94 Hz and use hysteresis near the threshold.
        r->state = r->fps >= target * (r->state == VKFT_PAUSE ? 0.96 : 0.99) ? VKFT_PAUSE : VKFT_GENERATE;
    }
    if (r->state != VKFT_GENERATE) return r->state;

    // Deduct the original from the available slots. Carry fractional
    // slots (e.g. one midpoint every other frame for 60 -> 90), but
    // never accumulate a burst of catch-up work after a late frame.
    r->credit += dt * target - 1;
    if (r->credit > 1.5) r->credit = 1.5;
    if (r->credit < -1) r->credit = -1;
    if (r->credit < 0.5) return VKFT_HISTORY_ONLY;
    r->credit -= 1;
    return VKFT_GENERATE;
}


// Game tickets go back to NVN unchanged. A generated slot normally has ID zero.
// For a trace only, place its ID in the half opposite nearby game tickets.
static inline uint32_t vkft_id(uint64_t ticket, uint64_t game, uint64_t seq) {
    if (ticket || !seq) return (uint32_t)ticket;
    uint32_t tag = ~(uint32_t)game & 0x80000000u;
    return tag | (1u + (uint32_t)(seq % 0x7fffffffu));
}

typedef struct { uint32_t id; uint64_t seq; int generated, sparse; } vkft_slot;

// Present thread only. Time adjacent images with existing display feedback.
// Receiving the second endpoint completes an interval, in either order.
// Missing feedback and reused slots must never create a long interval.
enum { VKFT_HISTORY = 64 };
typedef struct {
    uint64_t seq, game, refresh, filled, begin, end, acquire, submit, present, returned, want;
    uint64_t actual, earliest, margin;
    int gen;
} vkft_sample;

static inline int vkft_long(const vkft_sample *a, const vkft_sample *b) {
    return a->seq && a->seq + 1 == b->seq && a->actual && b->actual > a->actual &&
           a->refresh && a->refresh == b->refresh &&
           b->actual - a->actual >= 3 * b->refresh + (b->refresh + 1) / 2;
}

static inline unsigned vkft_arrive(vkft_sample *history, uint64_t seq, uint64_t actual, uint64_t earliest, uint64_t margin) {
    vkft_sample *s = &history[seq % VKFT_HISTORY];
    if (!seq || s->seq != seq || !actual || s->actual) return 0;
    s->actual = actual;
    s->earliest = earliest;
    s->margin = margin;
    return vkft_long(&history[(seq - 1) % VKFT_HISTORY], s) |
           (vkft_long(s, &history[(seq + 1) % VKFT_HISTORY]) << 1);
}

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

// A preemption between the gate check and the drain can exhaust the
// budget. Unsigned subtraction would turn that into a near-infinite wait.
static inline uint64_t vkft_remaining(uint64_t budget, uint64_t start, uint64_t now) {
    uint64_t elapsed = now - start;
    return elapsed < budget ? budget - elapsed : 0;
}

// Bound the optional wait to one refresh. A skipped or rejected submission
// leaves its fence unsignalled. Generated presents have their own pacing.
static inline uint64_t vkft_copy_budget(int enabled, int submitted, int generated, uint64_t refresh) {
    if (!enabled || !submitted || generated) return 0;
    return refresh && refresh < 20000000 ? refresh : 20000000;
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

// FG2 only. The upstream response IDs are independent of the HTP plan.
enum { VKFT_CONTROL = -1, VKFT_FAST, VKFT_INSTANT, VKFT_SMOOTH };

static inline int vkft_response(int mode, int predict) {
    if (mode == VKFT_INSTANT && !predict) return VKFT_CONTROL;
    return mode >= VKFT_FAST && mode <= VKFT_SMOOTH ? mode : VKFT_CONTROL;
}

// Bound the first slot without moving a late original in front of its
// midpoint. Keep the fractional grid and the ordinary path for other engines.
static inline uint64_t vkft_pair_next(uint64_t *last, int64_t *frac, uint64_t now, uint64_t period,
        uint64_t refresh, uint64_t vsync, int fg, int first, int pace, int grid, int lead,
        int mode, int original, uint64_t filled, int low_lead) {
    // Vela 0.32 queueTarget=0 caps only the first output. Keep Android's
    // one-refresh floor and let the second image follow the fractional chain.
    int trim = low_lead && first && (mode == VKFT_FAST || mode == VKFT_INSTANT);
    if (mode == VKFT_CONTROL || !fg || !grid || !vsync || !refresh || !pace ||
        (mode == VKFT_FAST && first && !trim))
        return vkft_next(last, frac, now, period, refresh, vsync, fg, first, pace, grid, lead);
    uint64_t prior = *last;
    uint64_t want = vkft_next(last, frac, now, period, refresh, vsync, 1, first, 0, 1, 0);
    uint64_t limit = want;
    if (trim) {
        uint64_t guard = period > refresh + refresh / 3 ? period - refresh / 2 : 0;
        uint64_t instant = period * 3 / 5;
        if (instant > refresh + refresh / 2) instant = refresh + refresh / 2;
        limit = now + (mode == VKFT_INSTANT && instant > guard ? instant : guard);
    } else if (mode == VKFT_INSTANT && original) {
        // Queue the real frame before inference. Pulling it all the way
        // back to the next refresh causes short/long pairs when the
        // prediction is ready just after a latch. Retain up to one tick.
        limit = now + period + refresh;
    } else if (mode == VKFT_FAST && original && filled && now > filled &&
               now - filled > 18000000 && now - filled > period * 136 / 100) {
        // The first image keeps the tested midpoint cap. Flush only a
        // delayed original (>18 ms and >68% of the source period).
        limit = now;
    } else if (mode == VKFT_SMOOTH && first) {
        // At most one source period. Never feed observed queue delays
        // back into the period or delay a target just to fill the queue.
        limit = now + 2 * period;
    }
    if (limit < want) {
        uint64_t slot = vkft_snap(limit, vsync, refresh);
        while (slot < now + refresh) slot += refresh;
        if (prior && slot < prior + refresh) slot = vkft_snap(prior + refresh, vsync, refresh);
        if (slot < want) { *last = slot; *frac = 0; }
    }
    return *last;
}

// Latest host submission that can still use the next chained midpoint slot.
// Preview on copies with no cap or late-frame correction. Advancing from
// "now" would move the deadline whenever the producer was already late.
static inline uint64_t vkft_deadline(uint64_t last, int64_t frac, uint64_t period, uint64_t refresh, uint64_t vsync) {
    if (!last || !refresh || !vsync || period < refresh) return 0;
    uint64_t target = vkft_next(&last, &frac, 0, period, refresh, vsync, 1, 1, 0, 1, 0);
    return target - refresh;
}
#endif
