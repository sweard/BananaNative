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
}
