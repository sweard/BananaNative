// PHX FrameManager. The fixed path returns one simulation tick per present regardless of
// elapsed time. Route only that path to the engine's own measured, filtered and bounded
// delta. Leave its interval logic, wall clock and all other callers alone.
#pragma once
#include <stdint.h>
#include <string.h>

static inline int phx_step_install(void *base, uint64_t size, uint64_t pc, uint32_t expected, uintptr_t flag) {
    if (!pc || (pc & 7) || pc > size || size - pc < 0x128 || !flag) return 0;
    uint8_t *code = (uint8_t *)base + pc;
    uint32_t hash = 2166136261u;
    // Through the last restore. PAC rewriting can change the return instruction.
    for (unsigned i = 0; i < 0x10c; ++i) hash = (hash ^ code[i]) * 16777619u;
    if (hash != expected) return 0;
    for (unsigned i = 0x110; i < 0x128; ++i) if (code[i]) return 0;

    // Keep the original fixed-rate load, compare and fallback when switched off live.
    // x9 is caller-saved and dead here. The six words after the return hold the
    // relocated fallback and the address of the host's atomic setting.
    uint32_t *p = (uint32_t *)code;
    memcpy(code + 0x110, p + 5, 12);
    p[0x11c/4] = 0x17fffff7;                 // b +0xf8 (epilogue)
    memcpy(code + 0x120, &flag, sizeof flag);
    memcpy(p + 5, p + 2, 8);
    p[2] = 0x580008c9;                       // ldr x9, literal at +0x120
    p[3] = 0x88dffd29;                       // ldar w9, [x9]
    p[4] = 0x35000169;                       // cbnz w9, +0x3c (measured path)
    p[7] = 0x5400008c;                       // b.gt +0x2c (reciprocal)
    p[8] = 0x1400003c;                       // b +0x110 (fixed fallback)
    return 1;
}
