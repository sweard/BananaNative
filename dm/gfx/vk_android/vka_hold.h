// How long the game is held between two frames while the GPU is the limit (vka_present.c mtl_present_hold), free of Vulkan so the host test
// (dm/host/tests/t_android_hold.c) can check it.
// A game that makes frames faster than the GPU draws them runs ahead until something stops it: its own fences, two or three frames on. It has read the
// controller by then, so each frame waits in the queue with input that gets older: 88 ms from the pad read to the last submission and 135 ms from there to the
// screen at 14 fps (Yoshi and the Mysterious Book, Chapter 1's page). Starting the frame later costs nothing as long as its work still reaches the queue before
// the GPU has done the frame before.
// Slack is that reserve: from a frame's last submission to the GPU's end of the frame before it; 0 or less means the GPU ran dry (the game, the replay or the
// screen is the limit). The hold is a time after the GPU's end of the frame two presents back, so it follows the GPU and does not add up from frame to frame.
// It grows by a part of the reserve above the margin and shrinks when the reserve is nearly used, judged by the second lowest slack of the last VKAH_N frames: a
// game has a slow frame of its own now and then (35-60 ms more in one of about 70 on that page, held or not), and one such frame says nothing about the next.
// Slow frames also come in twos and threes: three dry ones among the last eight take a quarter of a frame off at once. Five, or a dry time of two frames in all, end
// the hold: the GPU is no longer the limit
#ifndef VKA_HOLD_H
#define VKA_HOLD_H
#include <stdint.h>
#include <string.h>

enum { VKAH_N = 16, VKAH_COOL = 30 };
typedef struct {
    uint64_t hold;            // ns from the GPU's end of the frame two presents back to the game's next frame; 0: not held
    uint64_t gpu;             // ns between two frames' ends on a GPU that had work all the time (smoothed)
    int64_t slack[VKAH_N];    // the last frames' (slack[at - 1] the newest)
    int at, n, settle, cool;  // n: slacks taken since the start; settle: frames until a cut shows in the slack; cool: frames without growth after the hold ended
} vkah_t;

static inline uint64_t vkah_margin(const vkah_t *h) { return h->gpu / 8 > 6000000 ? h->gpu / 8 : 6000000; }

// One frame, in order: its slack, and the time between the GPU's ends of the two frames before it (0: not known)
static inline void vkah_frame(vkah_t *h, int64_t slack, uint64_t gpu) {
    if (gpu && slack > 0) {   // (one long frame counts as at most twice the usual)
        if (h->gpu && gpu > 2 * h->gpu) gpu = 2 * h->gpu;
        h->gpu = h->gpu ? (uint64_t)((int64_t)h->gpu + ((int64_t)gpu - (int64_t)h->gpu) / 4) : gpu;
    }
    h->slack[h->at] = slack; h->at = (h->at + 1) % VKAH_N;
    if (h->n < VKAH_N) h->n++;
    if (h->cool) h->cool--;
    if (h->settle) h->settle--;
    int dry = 0; int64_t idle = 0, low = INT64_MAX, second = INT64_MAX;
    for (int i = 1; i <= h->n; i++) {
        int64_t v = h->slack[(h->at - i + VKAH_N) % VKAH_N];
        if (i <= 8 && v <= 0) { dry++; idle -= v; }
        if (v < low) { second = low; low = v; } else if (v < second) second = v;
    }
    if (dry >= 5 || (dry >= 2 && idle > 2 * (int64_t)h->gpu)) { uint64_t g = h->gpu; memset(h, 0, sizeof *h); h->gpu = g; h->cool = VKAH_COOL; return; }
    if (dry >= 3 && slack <= 0) { uint64_t cut = h->gpu / 4; h->hold = h->hold > cut ? h->hold - cut : 0; h->settle = 8; return; }
    if (h->n < VKAH_N || h->settle || h->cool || !h->gpu) return;
    int64_t margin = (int64_t)vkah_margin(h), step = (int64_t)(h->gpu / 8);
    if (second < margin / 2) {
        int64_t cut = margin - second; if (cut > step) cut = step;
        h->hold = h->hold > (uint64_t)cut ? h->hold - (uint64_t)cut : 0;
        h->settle = VKAH_N;   // (the low frames leave the window first)
    } else if (second > margin) {
        int64_t up = (second - margin) / 4;
        h->hold += (uint64_t)(up < step ? up : step);
        if (h->hold > 2 * h->gpu) h->hold = 2 * h->gpu;
    }
}

// Until when the game is held: done2 the GPU's end of the frame two presents back, done1 of the last one (0: still running). A frame that took the GPU less
// time than the ones before moves the time forward, so a scene that gets lighter does not wait for the old one's time
static inline uint64_t vkah_until(const vkah_t *h, uint64_t done2, uint64_t done1) {
    uint64_t t = done2 + h->hold;
    if (done1) { uint64_t u = done1 + (h->hold > h->gpu ? h->hold - h->gpu : 0); if (u < t) t = u; }
    return t;
}

// The hold itself, over what the Vulkan layer (vka_present.c) or the test's model knows of the presents
typedef struct {
    int (*filled)(uint64_t tk, uint64_t *ns, uint64_t *fence);     // present tk: when its frame's last submission was handed to the queue, and that one's fence (0: not yet, or not known)
    int (*done)(uint64_t fence, uint64_t *at);                     // 1: the GPU has done it, at *at; 0: not yet; -1: done, but the time is no longer known
    uint64_t (*gates)(void);                                       // GPU waits for an event the CPU sets, made so far
    int (*wait)(uint64_t fence, uint64_t until, uint64_t gates);   // 1: the fence (0: none) is done; 0: the time has come; -1: more such waits than gates were made
    uint64_t (*now)(void);
} vkah_ops;
typedef struct { vkah_t h; uint64_t seen, gates; } vkah_run;   // seen: the newest frame whose slack was taken

static inline uint64_t vkah_min(uint64_t a, uint64_t b) { return a < b ? a : b; }

// Between present tk and the game's next frame, until the deadline at most; returns the time held (ns).
// Not in a game whose GPU work waits for an event the CPU sets (a gate, vka_dev.c): the held thread may be the one that sets it, after the present (The Legend of Zelda:
// Tears of the Kingdom), so the GPU would start later by the time held, and slack, taken from the submission, would not show it and let the hold grow. One made meanwhile ends the hold.
// A frame whose times are gone (the completion times go back 256 submissions: a load between two presents passes that) is skipped and the rule starts again: waited for,
// it stopped the loop for good and the last hold stayed, whatever the limit became
static inline uint64_t vkah_present(vkah_run *r, const vkah_ops *op, uint64_t tk, uint64_t deadline) {
    uint64_t t0 = op->now(), gates = op->gates(), ns, f, fill, at = 0, at1 = 0; int waited = 0;
    if (gates != r->gates || tk < 5) goto restart;
    if (r->h.hold) {   // stalled, or no time to hold: from the start again
        uint64_t limit = t0 + (r->h.gpu < 90000000 ? 2 * r->h.gpu : 180000000) + 20000000;
        waited = 1;
        if (!op->filled(tk - 2, &ns, &f) || op->wait(f, vkah_min(limit, deadline), gates) <= 0) goto restart;
    }
    if (r->seen + 8 < tk) { memset(&r->h, 0, sizeof r->h); r->seen = tk - 8; }
    for (uint64_t k = r->seen + 1; k < tk; k++) {   // every frame since whose slack is known: the GPU has done the one before it
        if (!op->filled(k, &fill, &f) || !op->filled(k - 1, &ns, &f)) break;
        int d = op->done(f, &at); if (!d) break;
        r->seen = k;
        if (d < 0) { memset(&r->h, 0, sizeof r->h); continue; }
        uint64_t was = 0; if (!op->filled(k - 2, &ns, &f) || op->done(f, &was) <= 0) was = 0;
        vkah_frame(&r->h, (int64_t)(at - fill), was && at > was ? at - was : 0);
    }
    if (r->h.hold && op->filled(tk - 2, &ns, &f) && op->done(f, &at) > 0) {
        uint64_t until = vkah_min(vkah_until(&r->h, at, 0), deadline);
        waited = 1;
        if (op->filled(tk - 1, &ns, &f)) {
            int w = op->wait(f, until, gates); if (w < 0) goto restart;
            if (w && op->done(f, &at1) > 0) until = vkah_min(vkah_until(&r->h, at, at1), deadline);
        }
        uint64_t now = op->now();
        if (until > now && op->wait(0, vkah_min(until, now + 200000000), gates) < 0) goto restart;
    }
    return waited ? op->now() - t0 : 0;
restart:
    memset(&r->h, 0, sizeof r->h); r->seen = tk; r->gates = op->gates();
    return waited ? op->now() - t0 : 0;
}
#endif
