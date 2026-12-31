// The render thread only offers guest addresses. It never waits on or calls a
// module. The worker takes one bounded batch per poll and reads via host.read.
#pragma once
#include <stdint.h>
#include <stdatomic.h>
#include <pthread.h>

enum { DUO_PANES = 2048 };
typedef struct {
    pthread_mutex_t lock;
    _Atomic int active;
    unsigned count, bank, consumed, size;
    uint64_t item[2][DUO_PANES];
} duo_panes;

static inline void duo_panes_offer(duo_panes *q, uint64_t pane) {
    if (!atomic_load_explicit(&q->active, memory_order_relaxed) || pthread_mutex_trylock(&q->lock)) return;
    if (q->active && q->count < DUO_PANES) q->item[q->bank][q->count++] = pane;
    pthread_mutex_unlock(&q->lock);
}

// Only the serialized companion worker consumes and stops the feed.
static inline uint64_t duo_panes_next(duo_panes *q) {
    if (q->consumed == q->size) {
        pthread_mutex_lock(&q->lock);
        q->active = 1;
        q->size = q->count;
        q->consumed = q->count = 0;
        q->bank ^= 1;
        pthread_mutex_unlock(&q->lock);
        return 0;
    }
    return q->item[1 - q->bank][q->consumed++];
}
static inline void duo_panes_stop(duo_panes *q) {
    pthread_mutex_lock(&q->lock);
    q->active = 0;
    q->size = q->consumed = q->count = 0;
    pthread_mutex_unlock(&q->lock);
}
