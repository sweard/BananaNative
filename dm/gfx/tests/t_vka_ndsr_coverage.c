#include "../vk_android/vka_ndsr_coverage.h"
#include <assert.h>

int main(void) {
    // Instruction stream for the scan, with two stores in main and a helper.
    uint32_t code[] = {0,0,0,0,0, (5u<<16)|15,5,7,0,0, (5u<<16)|54,1,7,0,2,
                       (4u<<16)|99,3,4,5, (4u<<16)|99,3,4,5, (1u<<16)|56,
                       (5u<<16)|54,1,8,0,2, (4u<<16)|57,1,9,10, (1u<<16)|56};
    size_t n = sizeof code / sizeof *code;
    assert(vka_ndsr_writes(code, n) == 2);
    assert(vka_ndsr_writes(code, n - 2) == 0);   // truncated
    code[29] = (4u<<16)|99;
    assert(vka_ndsr_writes(code, n) == 0);   // helper stores could repeat
    code[29] = (4u<<16)|57;
    code[15] = (4u<<16)|246;
    assert(vka_ndsr_writes(code, n) == 0);   // loop in main
    code[15] = 0;
    assert(vka_ndsr_writes(code, n) == 0);

    const uint16_t local[] = {128,1,1};
    assert(vka_ndsr_partial(30, local, 20,30,1, 3840,2160));
    assert(!vka_ndsr_partial(30, local, 20,30,1, 1920,1080));
    assert(!vka_ndsr_partial(30, local, 40,60,1, 3840,2160));
    assert(!vka_ndsr_partial(0, local, 1,1,1, 3840,2160));   // unknown
    assert(!vka_ndsr_partial(1, local, 1,2,3, 768,1));
    assert(vka_ndsr_partial(1, local, 1,2,3, 769,1));
    assert(!vka_ndsr_partial(30, local, UINT32_MAX,UINT32_MAX,UINT32_MAX, 3840,2160));

    uint32_t push[] = {0,0,1535,863, 0,0,3071,1727}, w = 3840, h = 2160;
    const uint8_t *p = (const uint8_t *)push;
    assert(vka_ndsr_region(p,30,local,32,48,1,1536,864,&w,&h));
    assert(w == 3072 && h == 1728);
    assert(vka_ndsr_region(p,30,local,64,24,1,1536,864,&w,&h));
    uint32_t handheld[] = {0,0,1279,719, 0,0,1919,1079};
    p = (const uint8_t *)handheld;
    w = 3840; h = 2160;
    assert(!vka_ndsr_region(p,30,local,40,14,1,1280,720,&w,&h));   // missing tile row
    assert(!vka_ndsr_region(p,30,local,40,15,2,1280,720,&w,&h));
    assert(!vka_ndsr_region(p,30,local,40,15,1,960,540,&w,&h));    // stale input
    assert(!vka_ndsr_region(p,29,local,40,15,1,1280,720,&w,&h));
    handheld[4] = 16;
    assert(!vka_ndsr_region(p,30,local,40,15,1,1280,720,&w,&h));   // offset
    handheld[4] = 0; handheld[6] = UINT32_MAX;
    assert(!vka_ndsr_region(p,30,local,40,15,1,1280,720,&w,&h));
    assert(w == 3840 && h == 2160);
    handheld[6] = 1919;
    assert(vka_ndsr_region(p,30,local,40,15,1,1280,720,&w,&h));
    assert(w == 1920 && h == 1080);
    assert(vka_ndsr_region(p,30,local,20,30,1,1280,720,&w,&h));
}
