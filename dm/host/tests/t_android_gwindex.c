// Differential check for pending writes. The index must preserve the order of
// every overlap, including writes that move inside the coalescing window.
#include <assert.h>
#include <stdio.h>
#include "../../gfx/vk_android/vka_gw_index.h"

static gw_t writes[2048];
static gw_index ix = {.spans = {.shift = 12, .max_cells = 64}};
static uint32_t seed = 103;
static uint32_t next(void) { return seed = seed * 1664525u + 1013904223u; }

static void check(int count, uint64_t a, uint64_t b) {
    int pos = 0;
    for (int i = gw_first(&ix, writes, count, a, b); i < count; i = gw_next(&ix, i)) {
        if (writes[i].lo >= b || writes[i].hi <= a) continue;
        while (pos < count && (writes[pos].lo >= b || writes[pos].hi <= a)) pos++;
        assert(i == pos);
        pos++;
    }
    for (; pos < count; pos++) assert(writes[pos].lo >= b || writes[pos].hi <= a);
}

int main(void) {
    gw_t log[] = {
        {.lo=8, .hi=16, .seq=1, .kind=GW_FILL, .fence=4},
        {.lo=0, .hi=8, .seq=2, .kind=GW_UPDATE},
        {.lo=12, .hi=20, .seq=3, .kind=GW_OPAQUE, .fence=5},
        {.lo=14, .hi=24, .seq=4, .kind=GW_OPAQUE},
        {.lo=24, .hi=32, .seq=5, .kind=GW_COPY},
    };
    uint64_t seen = 99;
    assert(!gw_direct(&ix, log, 5, 8, 24, 3, 5, &seen) && seen == 99);
    assert(gw_direct(&ix, log, 5, 8, 24, 4, 5, &seen) && seen == 2);
    assert(gw_direct(&ix, log, 5, 8, 24, 5, 5, &seen) && seen == 3);
    assert(gw_direct(&ix, log, 5, 8, 12, 4, 5, &seen) && seen == 5);
    assert(!gw_direct(&ix, log, 5, 7, 24, 5, 5, &seen));
    assert(!gw_direct(&ix, log, 5, 8, 25, 5, 5, &seen));
    // Fence 4 completed after the prepare scan. A partial upload at
    // sequence 0 must leave the fill eligible on the following scan.
    assert(gw_direct(&ix, log, 5, 8, 12, 4, 0, &seen) && seen == 0);
    assert(gw_direct(&ix, log, 5, 8, 24, 5, 1, &seen) && seen == 1);
    gw_index_reset(&ix);
    int count = 0;
    for (int round = 0; round < 32; round++) {
        while (count < 2048) {
            uint64_t a = next() % (16u << 20);
            writes[count] = (gw_t){.lo = a, .hi = a + (count % 71 ? 4096 : 300000)};
            count++;
            check(count, a, a + 1);
            if (count < GW_MOVABLE) continue;
            gw_t first = writes[count - GW_MOVABLE];
            memmove(&writes[count - GW_MOVABLE], &writes[count - GW_MOVABLE + 1], (GW_MOVABLE - 1) * sizeof first);
            writes[count - 1] = first;
            check(count, first.hi - 1, first.hi);
        }
        check(count, 0, UINT64_MAX);
        ix.spans.all = 1;   // insertion failure must fall back to a complete walk
        check(count, 0, 65536);
        for (int i = 0; i < count / 2; i++) writes[i] = writes[2 * i + 1];
        count /= 2;
        gw_index_reset(&ix);
        check(count, 0, UINT64_MAX);
    }
    vksx_free(&ix.spans);
    free(ix.bits);
    puts("t_android_gwindex: ok");
}
