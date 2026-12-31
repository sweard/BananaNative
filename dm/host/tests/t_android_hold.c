// The hold between two frames (dm/gfx/vk_android/vka_hold.h, vka_present.c mtl_present_hold) in a timing model: the game's thread (work c1, then its present), the replay (c2,
// at most one present behind) and the GPU (g) one after the other, with the game's own limit of three frames in flight and, where asked, the screen's refresh. Checked:
// a game the GPU limits keeps its rate (1 %) and its input reaches the GPU's end sooner; a game limited by its own work, by the replay, by the three stages running side by
// side or by the screen is as fast as without; a GPU time that halves, doubles or jumps up and down costs at most a few frames' reserve; frames whose times are not known
// are not held on, also after a load whose submissions push the completion times out of the history; a game whose GPU work waits for an event it sets after the present is not held
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../gfx/vk_android/vka_hold.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static uint64_t rng;
static double rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (double)(rng % 100000) / 100000; }
#define MS(x) ((uint64_t)((x) * 1e6))
enum { N = 3000 };
static uint64_t start[N], pres[N], fill[N], done[N];
typedef struct { double fps, lat, held; } res;   // frames a second, start to the GPU's end (mean), hold (mean) over the second half
typedef double (*gpu_fn)(int k);

static int hiccup;   // one frame in this many takes the game 50 ms more; negative: three close together in that many
static int subs, burst;   // submissions a frame; frame `burst` takes the game 600 ms more, with 300 submissions of a load's that the GPU does meanwhile
static uint64_t load_f, load_at;   // the last of those, and when it is done
static int event;   // the GPU's work of a frame waits for an event the game sets once it goes on after the present; 1: it is made with the submission, 2: from the middle of the run on
static uint64_t fence[N], vt; static int last;   // vt: the time; last: the newest frame whose GPU end is known

// What the hold sees of it at the time vt. The completion times go back 256 fences (vka_dev.c DONE_AT)
static int m_filled(uint64_t tk, uint64_t *ns, uint64_t *f) { int ok = (int)tk <= last + 1 && fill[tk] <= vt; *ns = ok ? fill[tk] : 0; *f = ok ? fence[tk] : 0; return ok; }
static int frame_of(uint64_t f) { int k = last + 1; while (k > 0 && fence[k] != f) k--; return k; }
static int m_done(uint64_t f, uint64_t *at) {
    int k = frame_of(f), n = last; *at = 0;
    if (k > last || done[k] > vt) return 0;
    while (n > 0 && done[n] > vt) n--;
    if ((load_f && load_at <= vt && load_f > fence[n] ? load_f : fence[n]) >= f + 256) return -1;
    *at = done[k]; return 1;
}
static uint64_t m_gates(void) { uint64_t n = 0; if (event) for (int k = event == 2 ? N / 2 : 0; k <= last + 1; k++) n += fill[k] <= vt; return n; }
static int m_wait(uint64_t f, uint64_t until, uint64_t gates) {
    if (m_gates() != gates) return -1;
    int k = f ? frame_of(f) : 0; uint64_t t = f && k <= last && done[k] < until ? done[k] : until, g = fill[last + 1];   // (the frame just presented is the only one that can still be handed over)
    if (event && (event == 1 || last + 1 >= N / 2) && g > vt && g <= t) { vt = g; return -1; }
    if (t > vt) vt = t;
    return f && k <= last && done[k] <= vt;
}
static uint64_t m_now(void) { return vt; }
static const vkah_ops ops = {m_filled, m_done, m_gates, m_wait, m_now};

static res run(int on, double c1, double c2, gpu_fn g, double jit, double vsync) {
    static vkah_run h; memset(&h, 0, sizeof h); rng = 88172645463325252ull; load_f = 0; double held = 0, lat = 0, before = 0;
    start[0] = MS(1000);
    for (int k = 0; k < N; k++) {
        #define J (1 + jit * (rnd() - .5))
        uint64_t p = start[k] + MS(c1 * J + ((hiccup > 0 && k % hiccup == hiccup - 1) || (hiccup < 0 && k % -hiccup % 3 == 0 && k % -hiccup < 9) ? 50 : 0) + (burst && k == burst ? 600 : 0));
        if (k >= 3 && p < done[k - 3]) p = done[k - 3];                                  // the game's own fences
        if (k && vsync > 0 && p < pres[k - 1] + MS(vsync)) p = pres[k - 1] + MS(vsync);   // the screen
        if (k >= 2 && p < fill[k - 2]) p = fill[k - 2];                                  // the replay is at most one present behind
        pres[k] = p;
        uint64_t f = (k && fill[k - 1] > p ? fill[k - 1] : p) + MS(c2 * J); fill[k] = f;
        if (burst && k == burst) { load_f = fence[k - 1] + 300; load_at = (done[k - 1] > start[k] ? done[k - 1] : start[k]) + MS(1); }
        fence[k] = (k ? fence[k - 1] : 0) + (uint64_t)(subs ? subs : 3) + (burst && k == burst ? 300 : 0);
        double gt = g(k) * J;
        vt = p; last = k - 1; uint64_t ret = on ? vkah_present(&h, &ops, (uint64_t)k, UINT64_MAX) : 0;   // (this frame's GPU end is not known yet: it may wait for the event)
        CHECK(vt >= p && ret == (ret ? vt - p : 0), "frame %d: held %llu, the time went on by %llu", k, (unsigned long long)ret, (unsigned long long)(vt - p));
        if (event == 2 && on && k == N / 2) CHECK(before > 40 && vt <= f, "a wait for the CPU made while the game is held %.1f ms does not end that: held %.1f ms, the wait came after %.1f", before, (double)ret / 1e6, (double)(f - p) / 1e6);
        before = (double)ret / 1e6;
        uint64_t next = vt, from = (event == 1 || (event == 2 && k >= N / 2)) && next > f ? next : f;
        done[k] = (k && done[k - 1] > from ? done[k - 1] : from) + MS(gt);
        if (k > N / 2) { held += (double)(next - p) / 1e6; lat += (double)(done[k] - start[k]) / 1e6; }
        if (k + 1 < N) start[k + 1] = next;
    }
    int m = N - 1 - N / 2;
    return (res){m * 1e9 / (double)(done[N - 1] - done[N / 2]), lat / m, held / m};
}
static double g70(int k) { (void)k; return 70; }
static double g43(int k) { (void)k; return 43; }
static double g25(int k) { (void)k; return 25; }
static double g15(int k) { (void)k; return 15; }
static double g8(int k) { (void)k; return 8; }
static double gstep(int k) { return k / 200 % 2 ? 30 : 70; }
static double galt(int k) { return k % 2 ? 30 : 50; }
static double gspike(int k) { return k % 97 ? 40 : 160; }
static double glight(int k) { return k < 1000 ? 70 : 5; }

int main(void) {
    struct { const char *what; double c1, c2; gpu_fn g; double jit, vsync, loss, gain; int hiccup, subs, burst, event; } t[] = {   // gain: at least this much sooner (ms)
        {"GPU 70 ms, game 12, replay 15", 12, 15, g70, .1, 0, .01, 80, 0, 0, 0, 0},
        {"GPU 43 ms, game 12, replay 15", 12, 15, g43, .1, 0, .01, 35, 0, 0, 0, 0},
        {"GPU 43 ms, uneven", 12, 15, g43, .5, 0, .02, 20, 0, 0, 0, 0},
        {"three stages of 15 ms side by side", 15, 15, g15, .1, 0, .03, -1, 0, 0, 0, 0},
        {"the replay the limit", 15, 40, g15, .1, 0, .005, -1, 0, 0, 0, 0},
        {"the game the limit", 40, 10, g15, .1, 0, .005, -1, 0, 0, 0, 0},
        {"60 fps screen, light GPU", 5, 4, g8, .2, 16.667, .005, -1, 0, 0, 0, 0},
        {"60 fps screen, GPU 15 ms", 5, 4, g15, .1, 16.667, .005, -1, 0, 0, 0, 0},
        {"GPU 70 and 30 ms in turns of 200 frames", 12, 15, gstep, .1, 0, .01, 30, 0, 0, 0, 0},
        {"GPU 50 and 30 ms frame by frame", 8, 10, galt, .1, 0, .03, 20, 0, 0, 0, 0},
        {"a frame of 160 ms among 40", 10, 12, gspike, .1, 0, .02, 20, 0, 0, 0, 0},
        {"GPU 70 ms, a slow game frame in 70", 12, 15, g70, .1, 0, .012, 80, 70, 0, 0, 0},
        {"GPU 43 ms, a slow game frame in 70", 12, 15, g43, .1, 0, .02, 30, 70, 0, 0, 0},
        {"GPU 70 ms, three slow frames in 90", 12, 15, g70, .1, 0, .03, 80, -90, 0, 0, 0},
        {"GPU 43 ms, a slow game frame in 6", 12, 15, g43, .1, 0, .06, 5, 6, 0, 0, 0},
        {"GPU 70 ms, 50 submissions a frame, a load", 12, 15, g70, .1, 0, .01, 80, 0, 50, 1000, 0},
        {"GPU 70 ms, a load, then GPU 5 ms", 12, 15, glight, .1, 0, .01, -1, 0, 50, 990, 0},
        {"GPU 70 ms, an event set after the present", 12, 15, g70, .1, 0, .005, -1, 0, 0, 0, 1},
        {"GPU 43 ms, an event set after the present", 12, 15, g43, .1, 0, .005, -1, 0, 0, 0, 1},
        {"GPU 25 ms, an event set after the present", 8, 10, g25, .1, 0, .005, -1, 0, 0, 0, 1},
        {"GPU 70 ms, such an event from half way on", 12, 15, g70, .1, 0, .005, -1, 0, 0, 0, 2},
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
        hiccup = t[i].hiccup; subs = t[i].subs; burst = t[i].burst; event = t[i].event;
        res a = run(0, t[i].c1, t[i].c2, t[i].g, t[i].jit, t[i].vsync), b = run(1, t[i].c1, t[i].c2, t[i].g, t[i].jit, t[i].vsync);
        printf("%-42s %5.1f -> %5.1f fps, start to GPU end %6.1f -> %6.1f ms, held %5.1f ms\n", t[i].what, a.fps, b.fps, a.lat, b.lat, b.held);
        CHECK(b.fps >= a.fps * (1 - t[i].loss), "%s: %.2f fps, %.2f held", t[i].what, a.fps, b.fps);
        if (t[i].gain > 0) CHECK(b.lat <= a.lat - t[i].gain, "%s: %.1f ms, %.1f held", t[i].what, a.lat, b.lat);
        else CHECK(b.lat <= a.lat + .5, "%s: %.1f ms, %.1f held", t[i].what, a.lat, b.lat);
    }
    vkah_t h; memset(&h, 0, sizeof h);   // no GPU times: never held
    for (int i = 0; i < 100; i++) vkah_frame(&h, (int64_t)MS(40), 0);
    CHECK(!h.hold, "held %llu ns without a GPU time", (unsigned long long)h.hold);
    for (int i = 0; i < 400; i++) vkah_frame(&h, (int64_t)MS(40), MS(40));   // a slack that never shrinks: bounded
    CHECK(h.hold && h.hold <= 2 * h.gpu, "hold %llu, not over two frames", (unsigned long long)h.hold);
    uint64_t was = h.hold; vkah_frame(&h, -(int64_t)MS(50), MS(40));
    CHECK(h.hold == was, "one slow frame changed the hold");
    vkah_t d = h; for (int i = 0; i < 2; i++) vkah_frame(&d, -(int64_t)MS(5), MS(40));
    CHECK(d.hold && d.hold < was, "three slow frames did not shorten the hold, or ended it");
    for (int i = 0; i < 2; i++) vkah_frame(&d, -(int64_t)MS(5), MS(40));
    CHECK(!d.hold && d.cool, "held on with the GPU dry five times");
    CHECK(vkah_until(&h, MS(100), 0) == MS(100) + h.hold, "until");
    CHECK(vkah_until(&h, MS(100), MS(110)) < MS(100) + h.hold, "a short frame does not move the time forward");
    // A deadline (an acquire waited for with a time limit) is never passed
    hiccup = subs = burst = event = 0; run(1, 12, 15, g70, .1, 0); last = N - 2;
    vkah_run r = {.h = {.hold = MS(100), .gpu = MS(70)}, .seen = N - 3}; vt = pres[N - 1];
    vkah_present(&r, &ops, N - 1, vt + MS(3)); CHECK(vt <= pres[N - 1] + MS(3), "held past the deadline");
    puts(fails ? "t_android_hold: FAILED" : "t_android_hold: ok");
    return fails != 0;
}
