#include <assert.h>
#include "../../gfx/vk_android/vka_color_alias.h"

int main(void) {
    // Locations 0..3 and 5 write. Location 5 must keep its original index.
    assert(vka_rp_color_gaps(0x2f) == 0x10);
    assert(vka_rp_color_gaps(0x3e) == 0);
    assert(vka_rp_color_gaps(0x81) == 0x7e);
    for (unsigned writes = 0; writes < 256; writes++) {
        unsigned gaps = vka_rp_color_gaps(writes);
        for (unsigned bit = 1; bit <= 128; bit <<= 1) {
            int between = (writes & (bit - 1)) && (writes & ~(2 * bit - 1));
            assert(!!(gaps & bit) == (between && !(writes & bit)));
        }
    }

    assert(vka_rp_color_owner(0x06, 0x0b) == 1);
    assert(vka_rp_color_owner(0x18, 0x0b) == 3);
    assert(vka_rp_color_owner(0x06, 0x04) == 2);
    for (unsigned views = 0; views < 256; views++) for (unsigned writes = 0; writes < 256; writes++) {
        int owner = vka_rp_color_owner(views, writes);
        unsigned active = views & writes;
        if (!views || __builtin_popcount(active) > 1) assert(owner == -1);
        else if (active) assert((1u << owner) == active);
        else assert(owner == __builtin_ffs(views) - 1);
    }
    return 0;
}
