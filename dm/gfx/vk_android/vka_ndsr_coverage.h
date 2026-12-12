#pragma once
#include <stddef.h>
#include <stdint.h>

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

// The spatial replacements fill the whole output. Keep the game's dispatch if
// even its upper bound falls short. Divide the required pixels up, rounding up,
// so large dispatches cannot overflow a product of group and local dimensions.
static inline int vka_ndsr_partial(uint32_t writes, const uint16_t local[3], uint32_t x, uint32_t y, uint32_t z, uint32_t w, uint32_t h) {
    if (!writes || !local[0] || !local[1] || !local[2]) return 0;
    uint64_t pixels = (uint64_t)w * h, lanes = (uint64_t)local[0] * local[1] * local[2];
    if (!pixels) return 0;
    uint64_t needed = ((pixels - 1) / writes) / lanes + 1;
    return !z || (uint64_t)x * y <= (needed - 1) / z;
}
