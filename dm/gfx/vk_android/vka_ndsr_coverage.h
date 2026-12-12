#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Upper bound on texels written per invocation of a translated NDSR compute module.
// Each OpImageWrite in a loop-free entry point runs at most once. Count both sides
// of branches. A loop or a helper that writes images makes the bound unknown (0).
static inline uint32_t vka_ndsr_writes(const uint32_t *w, size_t n) {
    uint32_t entry = 0, fn = 0, writes = 0;
    for (size_t i = 5; i < n;) {
        unsigned len = w[i] >> 16, op = w[i] & 65535;
        if (!len || len > n - i) return 0;
        if (op == 15) {   // OpEntryPoint
            if (entry || len < 3 || w[i + 1] != 5) return 0;   // GLCompute
            entry = w[i + 2];
        } else if (op == 54) {   // OpFunction
            if (len < 3) return 0;
            fn = w[i + 2];
        } else if (op == 56) fn = 0;   // OpFunctionEnd
        else if (op == 246 && fn == entry) return 0;   // OpLoopMerge
        else if (op == 99) {   // OpImageWrite
            if (!entry || fn != entry) return 0;
            writes++;
        }
        i += len;
    }
    return writes;
}

// Test whether the dispatch could cover a proposed rectangle. Divide the required pixels up, rounding up,
// so large dispatches cannot overflow a product of group and local dimensions.
static inline int vka_ndsr_partial(uint32_t writes, const uint16_t local[3], uint32_t x, uint32_t y, uint32_t z, uint32_t w, uint32_t h) {
    if (!writes || !local[0] || !local[1] || !local[2]) return 0;
    uint64_t pixels = (uint64_t)w * h, lanes = (uint64_t)local[0] * local[1] * local[2];
    if (!pixels) return 0;
    uint64_t needed = ((pixels - 1) / writes) / lanes + 1;
    return !z || (uint64_t)x * y <= (needed - 1) / z;
}

// NVN2 NDSR clamps each image write to c24[1].zw, then adds c24[1].xy.
// c24[0] describes the input the same way. Accept only full inputs and
// zero-origin outputs whose inclusive bounds agree with the workgroup grid.
// Other layouts keep the original dispatch rather than stretching into padding.
static inline int vka_ndsr_region(const uint8_t *push, uint32_t writes, const uint16_t local[3],
                                  uint32_t x, uint32_t y, uint32_t z, uint32_t iw, uint32_t ih, uint32_t *ow, uint32_t *oh) {
    if (writes != 30 || local[0] != 128 || local[1] != 1 || local[2] != 1 || z != 1) return 0;
    uint32_t c[8];
    memcpy(c, push, sizeof c);
    if (!iw || !ih || c[0] || c[1] || c[4] || c[5] || c[2] != iw - 1 || c[3] != ih - 1 || c[6] >= *ow || c[7] >= *oh) return 0;
    uint32_t w = c[6] + 1, h = c[7] + 1;
    if (w < iw || h < ih) return 0;
    // The two store patterns cover 96 x 36 or 48 x 72 texels per workgroup.
    if (!((x == (w - 1) / 96 + 1 && y == (h - 1) / 36 + 1) ||
          (x == (w - 1) / 48 + 1 && y == (h - 1) / 72 + 1))) return 0;
    *ow = w;
    *oh = h;
    return 1;
}
