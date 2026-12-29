#include "../phx_step.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
    uint32_t buf[80] = {0}, *p = buf + 2;
    for (unsigned i = 0; i < 68; ++i) p[i] = i + 1;
    uint32_t hash = 2166136261u;
    for (unsigned i = 0; i < 0x10c; ++i) hash = (hash ^ ((uint8_t *)p)[i]) * 16777619u;
    uintptr_t flag = (uintptr_t)buf;
    assert(!phx_step_install(buf, 0x12f, 8, hash, flag));
    assert(!phx_step_install(buf, sizeof buf, 8, hash ^ 1, flag));
    p[73] = 1;
    assert(!phx_step_install(buf, sizeof buf, 8, hash, flag));
    p[73] = 0;
    assert(phx_step_install(buf, sizeof buf, 8, hash, flag));
    assert(p[0] == 1 && p[1] == 2 && p[5] == 3 && p[6] == 4 && p[9] == 10);
    assert(p[67] == 68 && p[68] == 6 && p[69] == 7 && p[70] == 8);
    assert(!memcmp(p + 72, &flag, sizeof flag));
    assert(2 + ((p[2] >> 5) & 0x7ffff) == 72);
    assert(4 + ((p[4] >> 5) & 0x7ffff) == 15);
    assert(7 + ((p[7] >> 5) & 0x7ffff) == 11);
    assert(8 + (p[8] & 0x3ffffff) == 68);
    assert(71 + ((int32_t)(p[71] << 6) >> 6) == 62);
    assert(!phx_step_install(buf, sizeof buf, 8, hash, flag));
    puts("t_phx_step: OK");
}
