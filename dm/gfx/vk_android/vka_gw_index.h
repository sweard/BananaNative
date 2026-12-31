// Candidates for the existing ordered pending-write walks. Caller holds g_tmu.
#pragma once
#include "vka_gw.h"
#include "vka_spanix.h"

enum { GW_MOVABLE = 16 };   // gw_add can move duplicate writes within this tail
typedef struct {
    vksx spans;
    uint64_t *bits;
    int indexed, capacity, scans, active;
} gw_index;

static inline void gw_index_reset(gw_index *ix) {
    if (ix->indexed) vksx_clear(&ix->spans);
    ix->active = ix->indexed = ix->scans = 0;
}

// Leave small and rarely scanned logs alone. The prefix is append-only until
// compaction. Always scan the movable tail, including unindexed new writes.
static inline int gw_first(gw_index *ix, const gw_t *log, int count, uint64_t lo, uint64_t hi) {
    ix->active = 0;
    // Touching many cells costs more than walking the original array.
    if (count < 128 || hi <= lo || ((hi - 1) >> ix->spans.shift) - (lo >> ix->spans.shift) >= (uint64_t)count / 4) return 0;
    if (ix->scans < 16) { ix->scans++; return 0; }
    int end = count - GW_MOVABLE;
    if (end > ix->capacity) {
        size_t words = ((size_t)end + 63) / 64;
        uint64_t *bits = realloc(ix->bits, words * sizeof *bits);
        if (!bits) { gw_index_reset(ix); return 0; }
        ix->bits = bits;
        ix->capacity = (int)(words * 64);
    }
    while (ix->indexed < end) {
        int i = ix->indexed++;
        vksx_insert(&ix->spans, (uint32_t)i, log[i].lo, log[i].hi);
    }
    if (ix->spans.all || ix->spans.nwide >= (uint32_t)end / 4) return 0;
    if (!vksx_query(&ix->spans, lo, hi, (uint32_t)end, ix->bits)) return 0;
    ix->active = end;
    int i = vksx_next(ix->bits, end, 0);
    return i < 0 ? end : i;
}

static inline int gw_next(const gw_index *ix, int i) {
    if (++i >= ix->active) return i;
    int next = vksx_next(ix->bits, ix->active, i);
    return next < 0 ? ix->active : next;
}

// A partial upload must not advance the last full upload's sequence. A
// fence can complete after the prepare scan and before this query, and
// the CPU's dirty rows need not cover any of that write. Pending opaque
// stores can lower the cap. Known pending bytes require the full overlay.
static inline int gw_direct(gw_index *ix, const gw_t *log, int count,
                            uint64_t lo, uint64_t hi, uint64_t done,
                            uint64_t previous, uint64_t *seen) {
    for (int i = gw_first(ix, log, count, lo, hi); i < count; i = gw_next(ix, i)) {
        const gw_t *w = &log[i];
        if ((w->fence && w->fence <= done) || w->hi <= lo || w->lo >= hi) continue;
        if (w->kind != GW_OPAQUE) return 0;
        if (w->seq <= previous) previous = w->seq - 1;
    }
    *seen = previous;
    return 1;
}
