// A synthetic module with one display table and the three reviewed code sequences.
#include "../monolith_display.h"
#include <assert.h>

static const monolith_display_t row = {"test", 256, 16, 80, 120};
static const uint32_t image[80] = {
    [4] = 0xb9402909, [7] = 0xb9402d09, [10] = 0xb9402909, [13] = 0xb9402d09,
    [20] = 0x2a0403f4, [21] = 0x2a0303f5, [30] = 0x6b48055f, [34] = 0x6b4a057f,
    [64] = 3840, 2160, 3072, 1728, 2560, 1440, 1920, 1080,
};
static uint32_t work[80];

static int apply(monolith_display_t r, unsigned w, unsigned h, int phone) {
    return monolith_display_apply(&r, (uint8_t *)work, sizeof work, 192, 224, 288, w, h, phone);
}

int main(void) {
    memcpy(work, image, sizeof work);
    assert(apply(row, 2560, 1440, 0));
    assert(work[64] == 2560 && work[65] == 1440);
    assert(!memcmp(work, image, 256) && !memcmp(work + 66, image + 66, sizeof work - 264));

    memcpy(work, image, sizeof work);
    assert(!apply(row, 2560, 1441, 1) && !apply(row, 0, 0, 0));
    assert(!apply(row, 1280, 720, 0) && !apply(row, 7680, 4320, 1));
    monolith_display_t bad = row;
    bad.check = UINT32_MAX - 3;
    assert(!apply(bad, 2560, 1440, 1));
    bad = row;
    bad.table = 264;
    assert(!apply(bad, 2560, 1440, 0));
    work[34] ^= 1;  // even the last instruction must match before the first write
    assert(!apply(row, 2560, 1440, 1));
    work[34] ^= 1;
    work[66]--;
    assert(!apply(row, 2560, 1440, 1));
    work[66]++;
    assert(!memcmp(work, image, sizeof work));

    assert(apply(row, 2560, 1440, 1));
    assert(work[64] == 2560 && work[65] == 1440 && work[66] == 2560 && work[67] == 1440);
    assert(work[4] == 0x52818009 && work[7] == 0x5280d809 && work[10] == work[4] && work[13] == work[7]);
    assert(work[20] == 0x5280d814 && work[21] == 0x52818015);
    assert(work[30] == 0x710d815f && work[34] == 0x7118017f);
    assert(!memcmp(work + 68, image + 68, sizeof work - 272));
    return 0;
}
