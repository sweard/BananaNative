// The desired present time with frame generation (dm/gfx/vk_android/vka_fgtime.h, vka_present.c present_one) in a timing model: a panel at a fixed refresh, a
// present thread held by the swapchain (image n is taken once image n-2 is on screen: FIFO, three images) and a producer that makes the images at the requested
// rate (x2, x3 or x4 frame generation; it waits while two images are queued). Each image is shown at the first refresh at or after the time sent (the desired time
// less half a refresh). Checked for each rate and panel, with DM_LSFG_PACE_GAME on and off, without and with jitter on "now" and on the last present time, and with
// a reported refresh 0.05 % off the panel's: the long-run rate of the desired times is the requested rate (0.5 %), every time lies on the panel's refreshes, at least
// one refresh after now and after the time before. Also: the chain alone (no pull back, "now" far behind) keeps the requested rate; whole-refresh periods (60 fps on
// a 60 or 120 Hz panel) give the same number of refreshes for every image; without frame generation or with DM_VK_FG_GRID=0 the time is the chained one, not moved
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../gfx/vk_android/vka_fgtime.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint64_t rng = 88172645463325252ull;
static uint64_t rnd(uint64_t n) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return n ? rng % n : 0; }
static int64_t jit(int64_t j) { return j ? (int64_t)rnd((uint64_t)(2 * j + 1)) - j : 0; }

enum { N = 20000 };
static const uint64_t t0 = 1000000000000ull;
static double g_rt;   // the panel's true refresh (ns)
static uint64_t vs_at(int64_t k) { return t0 + (uint64_t)llround((double)k * g_rt); }
static uint64_t vs_on_or_after(uint64_t t) { return t <= t0 ? t0 : vs_at((int64_t)ceil((double)(t - t0) / g_rt - 1e-9)); }
static uint64_t vs_before(uint64_t t) { return t <= t0 ? t0 : vs_at((int64_t)floor((double)(t - t0) / g_rt)); }
static uint64_t dist_grid(uint64_t t) { uint64_t a = vs_before(t), b = vs_on_or_after(t); return t - a < b - t ? t - a : b - t; }

typedef struct { double rate, shown; int gaps[8]; int bad_grid, bad_floor, bad_order; } result;
static uint64_t sent[N], disp[N], nows[N];

// One run. fps: the requested rate; hz: the panel; mult: frame generation's multiplier (first image of each game frame); pace: DM_LSFG_PACE_GAME;
// jn: jitter on now (0..jn ns); jv: on the last present time (+-jv ns); err: the reported refresh against the panel's; chain: images always ready, the present
// thread held by the swapchain only
static result run(double fps, double hz, int mult, int pace, int64_t jn, int64_t jv, double err, int chain) {
    result r; memset(&r, 0, sizeof r);
    g_rt = 1e9 / hz;
    uint64_t R = (uint64_t)llround(g_rt * (1 + err)), P = (uint64_t)llround(1e9 / fps), last = 0, tp = t0;
    int64_t frac = 0;
    if (P < R) P = R;   // (vka_present.c: with frame generation at least one refresh)
    for (int n = 0; n < N; n++) {
        if (chain) tp = t0;
        else if (n) { tp += P; if (n >= 2 && nows[n - 2] > tp) tp = nows[n - 2]; }
        uint64_t now = tp;
        if (n >= 2 && disp[n - 2] > now) now = disp[n - 2];
        now += jn ? rnd((uint64_t)jn + 1) : 0;
        nows[n] = now;
        uint64_t vs = (uint64_t)((int64_t)vs_before(now) + jit(jv));
        uint64_t w = vkft_next(&last, &frac, now, P, R, vs, 1, n % mult == 0, pace, 1, mult == 2 && n % mult == 0);
        sent[n] = w; disp[n] = vs_on_or_after(w - R / 2);
        uint64_t tol = (uint64_t)jv + (uint64_t)(8 * fabs((double)R - g_rt)) + 2;
        if (dist_grid(w) > tol) r.bad_grid++;
        if (w < now + R) r.bad_floor++;
        if (n && w + 2 * tol < sent[n - 1] + R) r.bad_order++;   // (both times off the true refresh by up to tol: the last present time's jitter)
        if (n > N / 10) { long g = lround((double)(disp[n] - disp[n - 1]) / g_rt); r.gaps[g < 0 ? 0 : g > 7 ? 7 : g]++; }
    }
    int a = N / 10;
    r.rate = (N - 1 - a) / ((double)(sent[N - 1] - sent[a]) / 1e9);
    r.shown = (N - 1 - a) / ((double)(disp[N - 1] - disp[a]) / 1e9);
    return r;
}

// A midpoint ready 2.7 refreshes before its slot used to get pulled back by a refresh. Its original followed
// it back, then the next midpoint (ready 1.9 refreshes ahead) hit the floor and left a three-refresh gap.
static void midpoint_lead(void) {
    const uint64_t R = 8333333, P = 2 * R;
    for (int enable = 0; enable <= 1; enable++) {
        uint64_t last = t0 + 8 * R;
        int64_t frac = 0;
        int short_gaps = 0, long_gaps = 0;
        for (int i = 0; i < 120; i++) {
            uint64_t target = t0 + (10 + 4 * i) * R;
            uint64_t now = target - (i % 2 ? 19 : 27) * R / 10;
            for (int g = 1; g >= 0; g--) {
                uint64_t prev = last;
                uint64_t w = vkft_next(&last, &frac, now, P, R, t0, 1, g, 1, 1, enable && g);
                short_gaps += w - prev < P;
                long_gaps += w - prev > P;
                CHECK(w >= prev + R && w <= target + (g ? 0 : P), "order or accumulated lead at pair %d", i);
            }
        }
        CHECK(short_gaps == (enable ? 0 : 60) && long_gaps == short_gaps, "lead %d: %d short, %d long", enable, short_gaps, long_gaps);
    }
    // Compare both settings on identical state. Neither the grid nor the timing controls may be bypassed.
    const struct { uint64_t refresh, period; int grid, pace, first, feedback; } bypass[] = {
        {P,P,1,1,1,1}, {11111111,P,1,1,1,1}, {6944444,P,1,1,1,1}, {R,20000000,1,1,1,1},
        {R,P,0,1,1,1}, {R,P,1,0,1,1}, {R,P,1,1,0,1}, {R,P,1,1,1,0}
    };
    for (size_t i = 0; i < sizeof bypass / sizeof *bypass; i++) {
        uint64_t a = t0 + 8 * R, b = a, now = t0 + 73 * R / 10, vs = bypass[i].feedback ? t0 : 0;
        int64_t x = 1, y = x;
        vkft_next(&a, &x, now, bypass[i].period, bypass[i].refresh, vs, 1, bypass[i].first, bypass[i].pace, bypass[i].grid, 0);
        vkft_next(&b, &y, now, bypass[i].period, bypass[i].refresh, vs, 1, bypass[i].first, bypass[i].pace, bypass[i].grid, 1);
        CHECK(a == b && x == y, "midpoint lead changed bypass case %zu", i);
    }
    // A real 120.57 Hz sample. A large backlog must still be pulled back, retaining at least one refresh of spacing.
    uint64_t r = 8293953, last = t0 + 8 * r;
    int64_t frac = 9;
    uint64_t w = vkft_next(&last, &frac, t0 + 73 * r / 10, P, r, t0, 1, 1, 1, 1, 1);
    CHECK(w == t0 + 10 * r, "120.57 Hz lost a slot");
    last = t0 + 30 * r;
    w = vkft_next(&last, &frac, t0 + 10 * r, P, r, t0, 1, 1, 1, 1, 1);
    CHECK(w == t0 + 31 * r && !frac, "120.57 Hz backlog was not bounded");
}

static void gaps_str(const result *r, char *s, size_t n) {
    size_t o = 0; s[0] = 0;
    for (int g = 0; g < 8; g++) if (r->gaps[g] && o < n) o += (size_t)snprintf(s + o, n - o, " %d:%d", g, r->gaps[g]);
}

static void spike_feedback(void) {
    vkft_sample h[VKFT_HISTORY] = {0};
    for (uint64_t i = 63; i <= 66; i++) h[i % VKFT_HISTORY] = (vkft_sample){.seq = i, .refresh = 101};
    CHECK(!vkft_arrive(h, 63, 1000, 0, 0), "first sample");
    CHECK(!vkft_arrive(h, 65, 1708, 0, 0), "missing feedback");
    CHECK(vkft_arrive(h, 64, 1354, 1320, 14) == 3, "late middle sample across ring wrap");
    CHECK(h[0].margin == 14 && h[0].earliest == 1320, "feedback timing");
    CHECK(!vkft_arrive(h, 64, 1354, 0, 0), "duplicate feedback");
    CHECK(!vkft_arrive(h, 66, 2061, 0, 0), "below 3.5 periods");
    h[0] = (vkft_sample){.seq = 128, .refresh = 101};
    CHECK(!vkft_arrive(h, 64, 4000, 0, 0) && !h[0].actual, "overwritten");
    CHECK(!vkft_arrive(h, 128, 4000, 0, 0), "sequence hole");
    h[1] = (vkft_sample){.seq = 129, .refresh = 102};
    CHECK(!vkft_arrive(h, 129, 5000, 0, 0), "refresh change");
    h[2] = (vkft_sample){.seq = 130, .refresh = 102};
    CHECK(!vkft_arrive(h, 130, 0, 0, 0), "missing actual time");
    CHECK(vkft_arrive(h, 130, 5357, 0, 0) == 1, "exactly 3.5 periods");
}

static void midpoint_deadline(void) {
    const uint64_t r = 8000000, last = t0 + 40 * r, vsync = last - 3 * r;
    CHECK(!vkft_deadline(0, 0, 2*r, r, vsync) && !vkft_deadline(last, 0, 2*r, r, 0) &&
          !vkft_deadline(last, 0, 2*r, 0, vsync) && !vkft_deadline(last, 0, r-1, r, vsync), "unavailable timing");
    CHECK(vkft_deadline(last, 0, 2*r, r, vsync) == last+r, "two refresh midpoint");
    CHECK(vkft_deadline(last, -(int64_t)r/2, r+r/2, r, vsync) == last, "fraction carried");
    for (int i = 0; i < 1000; ++i) {
        uint64_t period = r + rnd(3*r), v = vsync + rnd(r);
        int64_t frac = jit(r/2);
        uint64_t limit = vkft_deadline(last, frac, period, r, v);
        for (int late = 0; late <= 1; ++late) {
            uint64_t copy = last;
            int64_t f = frac;
            uint64_t target = vkft_next(&copy, &f, limit+late, period, r, v, 1, 1, 1, 1, 1);
            CHECK(target == limit + (1+late)*r, "predicted floor at cutoff %d", i);
        }
    }
}

static void response_modes(void) {
    const uint64_t r = 8333333, now = t0 + 30*r, p = 2*r;
    CHECK(vkft_response(-1,1) == VKFT_CONTROL && vkft_response(3,1) == VKFT_CONTROL &&
          vkft_response(1,0) == VKFT_CONTROL && vkft_response(1,1) == VKFT_INSTANT,
          "unknown setting or unavailable prediction");
    for (int mode = -1; mode <= VKFT_SMOOTH; ++mode) {
        for (int flags = 0; flags < 16; ++flags) {
            uint64_t a = now + r, b = a, vs = flags & 8 ? t0 : 0;
            int64_t fa = 0, fb = 0;
            int fg = flags & 1, grid = flags & 2, pace = flags & 4;
            uint64_t old = vkft_next(&a,&fa,now,p,r,vs,fg,1,pace,grid,1);
            uint64_t got = vkft_pair_next(&b,&fb,now,p,r,vs,fg,1,pace,grid,1,mode,mode==VKFT_INSTANT,now,0);
            if (flags != 15 || mode == VKFT_CONTROL || mode == VKFT_FAST)
                CHECK(got == old && a == b && fa == fb, "unchanged control or bypass");
        }
        for (int trim = 0; trim <= 1; ++trim) for (int hz = 60; hz <= 120; hz += 30) {
            uint64_t tick = 1000000000 / hz, last = 0;
            int64_t frac = 0;
            for (int n = 0; n < 3000; ++n) {
                int first = !(n & 1), real = mode == VKFT_INSTANT ? first : !first;
                uint64_t filled = t0 + 10*tick + (n/2)*2*p + (n/2 % 57 == 0 ? 2*tick : 0);
                uint64_t t = filled + (mode == VKFT_INSTANT && first ? 0 : p) + n%5;
                uint64_t prior = last;
                uint64_t got = vkft_pair_next(&last,&frac,t,p,tick,t0,1,first,1,1,!real,mode,real,filled,trim);
                CHECK(got == last && got >= t+tick && got >= prior+tick && (got-t0)%tick == 0,
                      "slot floor/order mode %d hz %d input %d",mode,hz,n);
            }
        }
    }
    for (int mode = VKFT_FAST; mode <= VKFT_INSTANT; ++mode) {
        uint64_t a = now + r, b = a;
        int64_t fa = 0, fb = 0;
        uint64_t t = now + r/4;
        vkft_pair_next(&a,&fa,t,p,r,t0,1,1,1,1,1,mode,mode==VKFT_INSTANT,t,0);
        vkft_pair_next(&b,&fb,t,p,r,t0,1,1,1,1,1,mode,mode==VKFT_INSTANT,t,1);
        CHECK(a == now+3*r && b == now+2*r, "first slot lead mode %d",mode);
        vkft_pair_next(&b,&fb,t,p,r,t0,1,0,1,1,0,mode,mode==VKFT_FAST,t,1);
        CHECK(b == now+4*r, "second slot retains period mode %d",mode);
    }
    // At a spike, only Fast can shorten the delayed original's hold to one tick.
    for (int mode = -1; mode <= VKFT_SMOOTH; ++mode) {
        uint64_t last = now + r;
        int64_t frac = 0;
        uint64_t got = vkft_pair_next(&last,&frac,now,p,r,t0,1,0,1,1,0,mode,1,now-3*r,0);
        CHECK(got == now + (mode == VKFT_FAST ? 2 : 3)*r, "late flush mode %d",mode);
        last = now + r;
        got = vkft_pair_next(&last,&frac,now,p,r,t0,1,0,1,1,0,mode,1,now-p,0);
        CHECK(got == now + 3*r, "no early flush");
    }
}

static void fg2_targets(void) {
    const int targets[] = {60, 90, 120};
    for (int i = 0; i < 3; i++) {
        vkft_rate r = {0};
        int target = targets[i], step = -1;
        double t = 1;
        for (int n = 0; n < target; n++) {
            step = vkft_fg2_step(&r, target, 0, t, !n);
            CHECK(step == VKFT_MEASURE || step == VKFT_PAUSE, "%d: native-only start", target);
            if (n + 1 < target) t += 1.001 / target;
        }
        CHECK(step == VKFT_PAUSE, "%d: pause at nominal rate", target);
        for (int n = 0; n < target; n++)
            step = vkft_fg2_step(&r, target, 0, t += 1.0 / (0.98 * target), 0);
        CHECK(step == VKFT_PAUSE, "%d: avoid toggling near the threshold", target);
        for (int n = 0; n < target; n++)
            step = vkft_fg2_step(&r, target, 0, t += 2.0 / target, 0);
        CHECK(step == VKFT_GENERATE, "%d: resume at half rate", target);
        for (int n = 0; n < target; n++)
            step = vkft_fg2_step(&r, target, 0, t += 1.0 / target, 0);
        CHECK(step == VKFT_PAUSE, "%d: pause again on recovery", target);
        CHECK(vkft_fg2_step(&r, target, 0, t += 1, 0) == VKFT_MEASURE, "long gap");
        CHECK(vkft_fg2_step(&r, target, 30, t += 0.01, 0) == VKFT_MEASURE, "change game limit");
        CHECK(vkft_fg2_step(&r, 0, 30, t += 0.01, 0) == VKFT_GENERATE, "unlimited");
        CHECK(vkft_fg2_step(&r, 72, 30, t += 0.01, 0) == VKFT_GENERATE, "unknown target");
    }
    const int rates[][3] = {{30,60,30}, {30,120,30}, {40,60,20}, {45,90,45}, {60,90,30}, {60,120,60}, {90,60,0}};
    for (unsigned i = 0; i < sizeof rates / sizeof *rates; i++) {
        vkft_rate r = {0};
        int fps = rates[i][0], target = rates[i][1], ng = 0;
        for (int n = 0; n < 5 * fps; n++) {
            int step = vkft_fg2_step(&r, target, 0, 1 + (double)n / fps, !n);
            if (n >= fps) ng += step == VKFT_GENERATE;
        }
        CHECK(abs(ng - 4 * rates[i][2]) <= 1, "%d -> %d: %d generated in four seconds", fps, target, ng);
        CHECK(vkft_fg2_step(&r, target == 60 ? 90 : 60, 0, 6, 0) == VKFT_MEASURE, "change live target");
    }
}

int main(int argc, char **argv) {
    response_modes();
    fg2_targets();
    midpoint_deadline();
    spike_feedback();
    midpoint_lead();
    CHECK(vkft_id(0, 7, 0) == 0 && vkft_id(7, 7, 0) == 7, "tracing off");
    CHECK(vkft_id(7, 7, 88) == 7, "guest ticket changed");
    uint32_t id = vkft_id(0, 7, 88);
    CHECK(id >> 31 && id != vkft_id(0, 7, 89), "generated IDs must be distinct");
    CHECK(!(vkft_id(0, 0x80000000u, 88) >> 31), "guest ticket high bit");
    vkft_slot generated = {id, 88, 1, 1}, game = {7, 89, 0, 0};
    uint32_t late = id - 512, ticket = 7;
    CHECK(!vkft_feedback(&generated, &late) && late == id - 512, "stale result matched a new trace");
    CHECK(vkft_feedback(&game, &ticket) == 89 && ticket == 7, "game feedback hidden");
    CHECK(vkft_feedback(&generated, &id) == 88 && !id, "generated feedback reached NVN");
    CHECK(vkft_ticks(3, 0xfffffffe, 32) == 5 && vkft_ticks(4, 1, 64) == 3, "timestamp wrap");
    CHECK(vkft_remaining(16, 100, 110) == 6, "elapsed time counted");
    CHECK(!vkft_remaining(16, 100, 116), "deadline reached");
    CHECK(!vkft_remaining(16, 100, 140), "preempted before drain");
    CHECK(!vkft_remaining(0, 100, 100), "disabled");
    CHECK(!vkft_copy_budget(1, 0, 0, 10), "no submission");
    CHECK(!vkft_copy_budget(1, 1, 1, 10), "generated");
    CHECK(!vkft_copy_budget(0, 1, 0, 10), "disabled");
    CHECK(vkft_copy_budget(1, 1, 0, 10) == 10 && vkft_copy_budget(1, 1, 0, 0) == 20000000, "bounded");
    int verbose = argc > 1 && !strcmp(argv[1], "-v");
    static const struct { double fps, hz; } cases[] = {{60, 60}, {60, 90}, {60, 120}, {60, 144}, {30, 60}, {30, 90}, {40, 120}, {60, 165}};
    static const struct { int64_t jn, jv; double err; const char *name; } jits[] = {
        {0, 0, 0, "no jitter"}, {500000, 30000, 0, "jitter"}, {500000, 30000, 0.0005, "jitter, refresh +0.05 %"}, {500000, 30000, -0.0005, "jitter, refresh -0.05 %"}};
    char gs[96];
    if (verbose) printf("%-24s %-9s %-4s %-3s %10s %10s  refreshes between shown images\n", "noise", "case", "pace", "x", "desired/s", "shown/s");
    for (size_t j = 0; j < sizeof jits / sizeof *jits; j++)
        for (size_t c = 0; c < sizeof cases / sizeof *cases; c++)
            for (int pace = 1; pace >= 0; pace--)
                for (int m = 2; m <= 4; m++) {
                    result r = run(cases[c].fps, cases[c].hz, m, pace, jits[j].jn, jits[j].jv, jits[j].err, 0);
                    double e = fabs(r.rate / cases[c].fps - 1);
                    CHECK(e <= 0.005, "%g fps on %g Hz x%d pace %d (%s): %.3f desired times a second", cases[c].fps, cases[c].hz, m, pace, jits[j].name, r.rate);
                    CHECK(!r.bad_grid && !r.bad_floor && !r.bad_order, "%g fps on %g Hz x%d pace %d (%s): off the grid %d, under a refresh ahead %d, under a refresh after the one before %d",
                          cases[c].fps, cases[c].hz, m, pace, jits[j].name, r.bad_grid, r.bad_floor, r.bad_order);
                    if (verbose) { gaps_str(&r, gs, sizeof gs);
                        printf("%-24s %3g on %3g %-4d %-3d %10.3f %10.3f %s\n", jits[j].name, cases[c].fps, cases[c].hz, pace, m, r.rate, r.shown, gs); }
                }
    // The chain alone: no pull back, "now" far behind the chain (never limiting): after N images the time is within one refresh of N periods
    for (size_t c = 0; c < sizeof cases / sizeof *cases; c++) {
        g_rt = 1e9 / cases[c].hz;
        uint64_t R = (uint64_t)llround(g_rt), P = (uint64_t)llround(1e9 / cases[c].fps), last = 0, first = 0;
        int64_t frac = 0;
        if (P < R) P = R;
        for (int n = 0; n < N; n++) { uint64_t w = vkft_next(&last, &frac, t0, P, R, t0, 1, 0, 0, 1, 1); if (!n) first = w; }
        uint64_t want = first + (uint64_t)(N - 1) * P, d = last > want ? last - want : want - last;
        CHECK(d <= R, "chain alone, %g fps on %g Hz: %llu ns off %d periods", cases[c].fps, cases[c].hz, (unsigned long long)d, N - 1);
        if (verbose) printf("chain alone %3g on %3g: last time %.3f ms off %d periods\n", cases[c].fps, cases[c].hz, (double)d / 1e6, N - 1);
    }
    // Whole-refresh periods (60 fps x2 on a 60 or 120 Hz panel, also at 59.8 / 119.6 Hz, with jitter): every image is shown the same number of refreshes after the one before
    static const struct { double fps, hz; int k; } whole[] = {{60, 60, 1}, {60, 120, 2}, {59.8, 59.8, 1}, {59.8, 119.6, 2}, {30, 60, 2}, {40, 120, 3}};
    for (size_t c = 0; c < sizeof whole / sizeof *whole; c++)
        for (int pace = 0; pace <= 1; pace++) {
            result r = run(whole[c].fps, whole[c].hz, 2, pace, 500000, 30000, 0, 0);
            int other = 0; for (int g = 0; g < 8; g++) if (g != whole[c].k) other += r.gaps[g];
            CHECK(!other, "%g fps on %g Hz pace %d: %d images not %d refreshes after the one before", whole[c].fps, whole[c].hz, pace, other, whole[c].k);
        }
    // Without frame generation, or with DM_VK_FG_GRID=0: the chained time (the time before plus the period, never before now; DM_LSFG_PACE_GAME's pull back with
    // frame generation), not moved to the grid; the part of a refresh is dropped, so turning the grid on again starts from whole refreshes
    {
        uint64_t R = 16666667, last = 0; int64_t frac = 0;
        for (int fg = 0; fg <= 1; fg++)
            for (int n = 0; n < 2000; n++) {
                uint64_t now = t0 + (uint64_t)n * 20000000 + rnd(3000000), P = 25000000 + rnd(9000000), vs = t0 + rnd(1000000), prev = last;
                int first = n % 2 == 0;
                uint64_t want = prev ? prev + P : now;
                if (want < now) want = now;
                if (fg && first && prev && want > now + P) want = now + P > prev + R ? now + P : prev + R;
                frac = (int64_t)rnd(1000) - 500;
                uint64_t w = vkft_next(&last, &frac, now, P, R, vs, fg, first, 1, 0, 1);
                CHECK(w == want && last == want && frac == 0, "grid off, fg %d, image %d: %llu, the chained time %llu, part of a refresh %lld", fg, n, (unsigned long long)w,
                      (unsigned long long)want, (long long)frac);
            }
    }
    // A new chain (after a new swapchain, a new refresh, frame generation off: the caller sets *last to 0) starts from now: on the grid, a refresh ahead, nothing carried
    {
        uint64_t R = 11111111, last = 0; int64_t frac = 1234567;
        uint64_t now = t0 + 5000000, w = vkft_next(&last, &frac, now, 16666667, R, t0, 1, 1, 1, 1, 1);
        CHECK(frac == 0 && w >= now + R && w < now + 2 * R && (w - t0) % R == 0, "new chain: %llu, part %lld", (unsigned long long)(w - now), (long long)frac);
        // 1.5 refreshes: 2, 1, 2, 1 refreshes from there
        uint64_t prev = w; int steps[6];
        for (int i = 0; i < 6; i++) { w = vkft_next(&last, &frac, now, 16666667, R, t0, 1, 0, 1, 1, 1); steps[i] = (int)((w - prev + R / 2) / R); prev = w; }
        CHECK(steps[0] + steps[1] == 3 && steps[2] + steps[3] == 3 && steps[4] + steps[5] == 3 && steps[0] != steps[1], "1.5 refreshes: %d %d %d %d %d %d", steps[0], steps[1], steps[2],
              steps[3], steps[4], steps[5]);
    }
    // DM_LSFG_PACE_GAME pulls a chain running ahead back to one hold from now (still a refresh after the one before), on the grid, and starts the part of a refresh again
    {
        uint64_t R = 11111111, now = t0 + 100 * R, last = now + 10 * R; int64_t frac = 3000000;
        uint64_t w = vkft_next(&last, &frac, now, 16666667, R, t0, 1, 1, 1, 1, 1);
        CHECK(w == last && w == now + 11 * R && frac == 0, "pull back: %lld refreshes from now, part %lld", (long long)((int64_t)(w - now) / (int64_t)R), (long long)frac);
        last = now + 2 * R; frac = -3000000;   // the pull back finds the time already a refresh after the one before: kept with its part
        w = vkft_next(&last, &frac, now - 20 * R, 16666667, R, t0, 1, 1, 1, 1, 1);
        CHECK(w == now + 3 * R && frac == 16666667 - 3000000 - (int64_t)R, "kept chain: %lld ns from now, part %lld", (long long)(w - now), (long long)frac);
    }
    printf("t_android_fgtime: %s (%d)\n", fails ? "FAIL" : "ok", fails);
    return fails != 0;
}
