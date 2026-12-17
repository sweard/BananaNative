#pragma once
#include <stdint.h>

// Relative times at bridge entry. No shared clock epoch or additional GPU query.
typedef struct {
    uint64_t budget_ns, reserve_ns, cap_ns;
    uint64_t ready_ns, allowance_ns, waited_ns;
    int adaptive, pending, timed_out;
} VelaSchedule;

// Present thread only. Measure from the graph gate through synthesis submission.
typedef struct {
    uint64_t cost_ns, refresh_ns;
    unsigned good;
} VelaPredictor;

static inline void vela_observe(VelaPredictor *p, uint64_t cost, int missed) {
    if (cost >= p->cost_ns) p->cost_ns = cost;
    else p->cost_ns -= (p->cost_ns - cost) / 8;
    if (missed) p->good = 0;
    else if (p->good < 4) ++p->good;
}

static inline VelaSchedule vela_schedule(VelaPredictor *p, uint64_t refresh, uint64_t budget) {
    // Match refresh_poll: a driver estimate drifting by <1% stays on the same grid.
    uint64_t delta = refresh > p->refresh_ns ? refresh - p->refresh_ns : p->refresh_ns - refresh;
    if (!p->refresh_ns || delta * 100 >= p->refresh_ns) {
        p->cost_ns = p->good = 0;
    }
    p->refresh_ns = refresh;
    VelaSchedule s = {0};
    s.budget_ns = budget;
    if (p->good == 4 && refresh && p->cost_ns) {
        // A full refresh of margin protects frames already close to missing
        // the compositor's latch. Spend at most half the remaining slack.
        s.reserve_ns = p->cost_ns + refresh;
        s.cap_ns = refresh / 4;
    }
    return s;
}

static inline uint64_t vela_allowance(const VelaSchedule *s, uint64_t elapsed) {
    if (elapsed >= s->budget_ns || s->budget_ns - elapsed <= s->reserve_ns) return 0;
    uint64_t half = (s->budget_ns - elapsed - s->reserve_ns) / 2;
    return half < s->cap_ns ? half : s->cap_ns;
}

// A timed lock can wake late even when SR released the gate successfully.
// Count that separately from both a lock timeout and a missed submission.
static inline int vela_overrun(const VelaSchedule *s) {
    return s->waited_ns > s->allowance_ns;
}

static inline void vela_complete(VelaPredictor *p, const VelaSchedule *s, uint64_t elapsed) {
    uint64_t cost = elapsed - s->ready_ns - s->waited_ns;
    vela_observe(p, cost, elapsed > s->budget_ns || s->timed_out || vela_overrun(s));
}
