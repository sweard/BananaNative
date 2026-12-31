// Prewarm list ordering and heavy-compute lane scheduler (vka_pso.c pw_start / pw_main), free of Vulkan so host tests (dm/host/tests/t_android_pworder.c) check it.
//  - Graphics first (DM_VK_PREWARM_ORDER=1, default): mesh pipelines first (handled one-at-a-time by thread 0 when native mesh is on, skipped when lowered to compute),
//    then graphics and compute buckets. Synchronous dispatches can stall the frame thread just like kept draws, so the scheduler can interleave imported
//    compute records with graphics. With asynchronous compute requested, graphics keeps priority and dispatches have a bounded wait (DM_VK_CS_WAIT_MS).
//  - Heavy-compute lane (DM_VK_PREWARM_HEAVY_LANES, default 1): at most N prewarm threads at a time may compile a compute key on .heavy or one whose active compile has
//    already exceeded DM_VK_PREWARM_HEAVY_MS. Other threads skip ahead past held heavy compute keys to graphics or non-heavy keys and return to held keys later; no key
//    is ever dropped.
//  - DM_VK_PREWARM_ORDER=0 restores v0.3.51's order (mesh, compute, graphics) and ungated heavy-compute behavior.
#ifndef VKA_PWORDER_H
#define VKA_PWORDER_H
#include "vka_pwlist.h"
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

enum { VKPO_MAX_THREADS = 8 };

typedef struct {
    size_t off;
    uint64_t cs_key, priority;
    uint32_t first;   // prior first-use frame plus one, zero for stale or unknown
    uint8_t kind;
    uint8_t state;   // 0 = pending, 1 = taken
} vkpo_item;

typedef struct {
    uint8_t active;
    uint8_t is_cs;
    uint8_t known_heavy;
    uint64_t t0_ns;
} vkpo_slot;

typedef struct {
    vkpo_item *items;
    uint32_t n;
    uint32_t nm;       // count of VKA_PW_MESH records at [0, nm)
    uint32_t limit;    // min(n, DM_VK_PREWARM_MAX)
    uint32_t head;     // lowest index in [nm, limit) that may still be pending
    uint32_t import_next, import_after;  // optional compute seed among synchronous dispatches
    uint32_t mixed_end;   // end of alternating history and recipe dispatches
    int heavy_lanes;
    uint64_t heavy_ns;
    vkpo_slot slots[VKPO_MAX_THREADS];
} vkpo_queue;

static inline int vkpo_bucket(uint8_t kind, int order) {
    if (kind == VKA_PW_MESH) return 0;
    if (order) return kind == VKA_PW_CS ? 2 : 1;   // graphics (and any kind > VKA_PW_MESH) before compute
    return kind == VKA_PW_CS ? 1 : 2;              // v0.3.51: compute before graphics
}

static inline int vkpo_init(vkpo_queue *q, const uint8_t *load_buf, uint32_t n, uint32_t max, int order, int heavy_lanes, uint64_t heavy_ns) {
    memset(q, 0, sizeof *q);
    q->n = n;
    q->limit = n < max ? n : max;
    q->heavy_lanes = heavy_lanes < 1 ? 1 : heavy_lanes;
    q->heavy_ns = heavy_ns;
    q->items = malloc((n ? n : 1) * sizeof *q->items);
    if (!q->items) return 0;
    uint32_t cnt[3] = {0, 0, 0};
    size_t o = 0;
    for (uint32_t j = 0; j < n; j++) {
        pwrec r; memcpy(&r, load_buf + o, sizeof r);
        cnt[vkpo_bucket(r.kind, order)]++;
        o += vka_pw_size(&r);
    }
    uint32_t pos[3] = {0, cnt[0], cnt[0] + cnt[1]};
    o = 0;
    for (uint32_t j = 0; j < n; j++) {
        pwrec r; memcpy(&r, load_buf + o, sizeof r);
        int b = vkpo_bucket(r.kind, order);
        q->items[pos[b]++] = (vkpo_item){.off = o, .cs_key = r.kind == VKA_PW_CS ? r.key[0] : 0, .kind = r.kind, .state = 0};
        o += vka_pw_size(&r);
    }
    q->nm = cnt[0];
    q->head = q->nm < q->limit ? q->nm : q->limit;
    return 1;
}

static inline void vkpo_free(vkpo_queue *q) {
    free(q->items);
    q->items = NULL;
    q->n = q->nm = q->limit = q->head = 0;
}

static inline int vkpo_heavy_active(const vkpo_queue *q, uint64_t now_ns) {
    int c = 0;
    for (int t = 0; t < VKPO_MAX_THREADS; t++) {
        const vkpo_slot *s = &q->slots[t];
        if (!s->active || !s->is_cs) continue;
        if (s->known_heavy || (q->heavy_ns > 0 && s->t0_ns > 0 && now_ns >= s->t0_ns && (now_ns - s->t0_ns) >= q->heavy_ns)) c++;
    }
    return c;
}

// Exact history and build recipes can fill the retained list. Speculative
// imports keep their original budget. Callers still apply explicit limits.
enum { VKPO_DEFAULT = 8192, VKPO_EXACT = 16384 };
static inline uint32_t vkpo_auto_limit(uint32_t n) {
    return n < VKPO_DEFAULT ? VKPO_DEFAULT : n > VKPO_EXACT ? VKPO_EXACT : n;
}

// Cold starts keep the Strong live limits. Only shrink the scheduled share
// for the class whose exact pipelines the driver could supply without compiling.
enum { VKPO_DISK_SAMPLE = 8, VKPO_DISK_WARM = 64 };
typedef struct { unsigned expected, ready; } vkpo_sample;
static inline int vkpo_probe_index(unsigned count, unsigned index, unsigned picked) {
    return count <= VKPO_DISK_SAMPLE || index == (uint64_t)picked * (count - 1) / (VKPO_DISK_SAMPLE - 1);
}
// The saved history also contains the previous launch's bundled recipes.
// Keep their identities separately while probing, before history deduplication.
typedef struct { uint64_t *keys; size_t cap, count; } vkpo_set;
static inline size_t vkpo_slot_for(const vkpo_set *set, uint64_t h) {
    size_t i = h & (set->cap - 1);
    while (set->keys[i] && set->keys[i] != h) i = (i + 1) & (set->cap - 1);
    return i;
}
static inline int vkpo_contains(const vkpo_set *set, uint64_t h) {
    return set->cap && set->keys[vkpo_slot_for(set, h ? h : 1)];
}
// 1 new, 0 duplicate, -1 out of memory
static inline int vkpo_insert(vkpo_set *set, uint64_t h) {
    if (!h) h = 1;
    if (set->count >= set->cap / 2) {
        vkpo_set next = {.cap = set->cap ? 2 * set->cap : 1024, .count = set->count};
        next.keys = calloc(next.cap, sizeof *next.keys);
        if (!next.keys) return -1;
        for (size_t i = 0; i < set->cap; i++) {
            uint64_t key = set->keys[i];
            if (key) next.keys[vkpo_slot_for(&next, key)] = key;
        }
        free(set->keys);
        *set = next;
    }
    size_t i = vkpo_slot_for(set, h);
    if (set->keys[i]) return 0;
    set->keys[i] = h;
    set->count++;
    return 1;
}

// One cursor per source and class so a large bundled list cannot crowd out local history.
typedef struct { unsigned count, seen, picked; } vkpo_cursor;
static inline int vkpo_sample_record(vkpo_cursor *cursor, int pass) {
    if (!pass) { cursor->count++; return 0; }
    if (!vkpo_probe_index(cursor->count, cursor->seen++, cursor->picked)) return 0;
    cursor->picked++;
    return 1;
}
static inline int vkpo_verified(const vkpo_sample samples[2]) {
    return (samples[0].expected || samples[1].expected) &&
           samples[0].expected == samples[0].ready && samples[1].expected == samples[1].ready;
}
static inline unsigned vkpo_disk_target(int live, int cs, vkpo_sample sample) {
    unsigned cold = cs ? 384 : 1536;
    unsigned target = sample.expected ? cold - (cold - VKPO_DISK_WARM) * sample.ready / sample.expected : cold;
    return live > 0 && (unsigned)live < target ? (unsigned)live : target;
}

// Use the same handle budgets at startup and when retiring old pipelines.
static inline int vkpo_graphics_limit(int saver, int limit) {
    return limit < 0 ? (saver ? 1536 : 4096) : limit;
}
static inline int vkpo_compute_default(int saver) { return saver ? 384 : 1024; }

// Large automatic queues can exhaust first-scene headroom before the
// extension check at 8192. Strong also protects small and manual queues.
static inline int vkpo_guard_boot(int saver, int automatic, uint32_t count) {
    return saver >= 2 || (automatic && count > (unsigned)(vkpo_graphics_limit(saver, -1) + vkpo_compute_default(saver)));
}

// A warm driver cache still needs live handles. On repeat, avoid rebuilding
// more than the trim targets before the first scene can use them. Compact
// only the scheduled prefix, preserving rank, mesh priority and file offsets.
static inline uint32_t vkpo_fit_cache(vkpo_queue *q, int graphics, int compute) {
    uint32_t w = 0, mesh = 0, ng = 0, nc = 0;
    for (uint32_t i = 0; i < q->limit; i++) {
        vkpo_item it = q->items[i];
        if (it.kind == VKA_PW_CS) {
            if (compute > 0 && nc >= (unsigned)compute) continue;
            nc++;
        } else {
            if (graphics > 0 && ng >= (unsigned)graphics) continue;
            ng++;
            mesh += it.kind == VKA_PW_MESH;
        }
        q->items[w++] = it;
    }
    uint32_t deferred = q->limit - w;
    q->nm = q->head = mesh;
    q->limit = q->n = w;
    return deferred;
}

// Before fitting a repeat queue, give new build recipes a turn alongside
// local dispatches. Limit the promoted recipes to a quarter of the live
// budget. Preserve order within each source and leave manifest guesses last.
static inline unsigned vkpo_mix_compute(vkpo_queue *q, size_t history, size_t exact, unsigned budget) {
    uint32_t first = q->limit;
    while (first > q->nm && q->items[first - 1].kind == VKA_PW_CS) first--;
    uint32_t split = first;
    while (split < q->limit && q->items[split].off < history) split++;
    uint32_t pairs = 0;
    while (pairs < budget / 4 && pairs < split - first && split + pairs < q->limit &&
           q->items[split + pairs].off < exact) pairs++;
    if (!pairs) return 0;
    vkpo_item *recipes = malloc(pairs * sizeof *recipes);
    if (!recipes) return 0;
    vkpo_item *cs = q->items + first;
    memcpy(recipes, q->items + split, pairs * sizeof *recipes);
    memmove(cs + 2 * pairs, cs + pairs, (split - first - pairs) * sizeof *cs);
    for (uint32_t i = pairs; i-- > 0;) {
        cs[2 * i] = cs[i];
        cs[2 * i + 1] = recipes[i];
    }
    free(recipes);
    // Relative to the compute bucket, which moves during cache fitting.
    q->mixed_end = 2 * pairs;
    return pairs;
}

// Include recorded dispatches when start is zero. Keep the queue sorted
// for scene lookups and never move work over the user-selected limit.
enum { VKPO_IMPORT_INTERVAL = 8 };
static inline void vkpo_imports(vkpo_queue *q, size_t start) {
    q->import_next = q->limit;
    while (q->import_next > q->nm) {
        vkpo_item *it = q->items + q->import_next - 1;
        if (it->kind != VKA_PW_CS || it->off < start) break;
        q->import_next--;
    }
    // During the mixed prefix keep the original local cadence and insert
    // one recipe halfway to the next local dispatch.
    if (q->mixed_end) q->mixed_end += q->import_next;
    q->import_after = q->nm + (q->mixed_end ? VKPO_IMPORT_INTERVAL / 2 : VKPO_IMPORT_INTERVAL);
}

// Pick the next item in [nm, limit) for thread tid. Caller holds the queue mutex.
// Returns 1 with *out_idx set when an item is claimed (slot tid becomes active).
// Returns 0 when nothing can start now: *out_wait is 1 if held heavy compute keys remain, 0 if all items are taken.
static inline int vkpo_pick(vkpo_queue *q, int tid, uint64_t now_ns, int (*is_heavy)(void *ctx, uint64_t key), void *ctx, uint32_t *out_idx, int *out_wait) {
    *out_wait = 0;
    if (!q->items || tid < 0 || tid >= VKPO_MAX_THREADS) return 0;
    q->slots[tid] = (vkpo_slot){0};
    while (q->head < q->limit && q->items[q->head].state) q->head++;
    if (q->head >= q->limit) return 0;
    int heavy_full = vkpo_heavy_active(q, now_ns) >= q->heavy_lanes;
    // A synchronous dispatch can stall just like a kept graphics draw.
    // Admit one eligible compute job per graphics interval. Known heavy
    // jobs stay in the normal queue and retain the existing lane rules.
    if (q->import_after && q->head >= q->import_after && q->head < q->import_next &&
        q->items[q->head].kind == VKA_PW_GFX && !heavy_full) {
        while (q->import_next < q->limit) {
            uint32_t i = q->import_next++;
            vkpo_item *it = q->items + i;
            if (it->state || (is_heavy && is_heavy(ctx, it->cs_key))) continue;
            it->state = 1;
            q->import_after = q->head + (q->import_next < q->mixed_end ? VKPO_IMPORT_INTERVAL / 2 : VKPO_IMPORT_INTERVAL);
            q->slots[tid] = (vkpo_slot){.active = 1, .is_cs = 1};
            *out_idx = i;
            return 1;
        }
    }
    int saw_held = 0;
    for (uint32_t i = q->head; i < q->limit; i++) {
        vkpo_item *it = &q->items[i];
        if (it->state) continue;
        int h = it->kind == VKA_PW_CS && is_heavy && is_heavy(ctx, it->cs_key);
        if (h && heavy_full) { saw_held = 1; continue; }
        it->state = 1;
        if (i == q->head) { while (q->head < q->limit && q->items[q->head].state) q->head++; }
        q->slots[tid] = (vkpo_slot){.active = 1, .is_cs = it->kind == VKA_PW_CS, .known_heavy = (uint8_t)h, .t0_ns = 0};
        *out_idx = i;
        return 1;
    }
    *out_wait = saw_held;
    return 0;
}

static inline void vkpo_compiling(vkpo_queue *q, int tid, uint64_t now_ns) {
    if (tid >= 0 && tid < VKPO_MAX_THREADS && q->slots[tid].active) q->slots[tid].t0_ns = now_ns;
}

static inline void vkpo_done(vkpo_queue *q, int tid) {
    if (tid >= 0 && tid < VKPO_MAX_THREADS) q->slots[tid] = (vkpo_slot){0};
}

static inline int vkpo_has_pending(const vkpo_queue *q) {
    return q->items && q->head < q->limit;
}
#endif
