#include "../vk_android/vka_fsr4_sgsr.h"
#include <assert.h>

int main(void) {
    assert(vka_fsr4_promote(1024, 576, 1536, 864));
    assert(!vka_fsr4_promote(1536, 864, 2048, 1152));
    assert(!vka_fsr4_promote(1024, 576, 1920, 1080));
    assert(!vka_fsr4_promote(1024, 576, 1536, 860));
    assert(!vka_fsr4_promote(768, 432, 1280, 720));   // 2.5x selects Ultra Performance
    assert(!vka_fsr4_promote(1536, 864, 1280, 720));

    assert(vka_gsr2_promote(1440, 1024, 576, 1536, 864));
    assert(vka_gsr2_promote(1080, 1024, 576, 1536, 864));
    assert(vka_gsr2_promote(1080, 792, 444, 1280, 720));
    assert(vka_gsr2_promote(1080, 768, 432, 1280, 720));
    assert(!vka_gsr2_promote(0, 792, 444, 1280, 720));
    assert(!vka_gsr2_promote(1440, 792, 444, 1280, 720));
    assert(!vka_gsr2_promote(1080, 792, 444, 1536, 864));
    assert(!vka_gsr2_promote(1080, 792, 444, 1276, 720));
    assert(!vka_gsr2_promote(1080, 792, 448, 1280, 720));
    assert(!vka_gsr2_promote(1080, 792, 445, 1280, 720));
    assert(!vka_gsr2_promote(0, 1024, 576, 1536, 864));
    assert(!vka_gsr2_promote(2160, 1024, 576, 1536, 864));
    assert(!vka_gsr2_promote(1080, 1024, 576, 1920, 1080));
    assert(!vka_gsr2_promote(1440, 1024, 576, 2560, 1440));
    assert(!vka_gsr2_promote(1440, 1024, 576, 1536, 860));
    assert(!vka_gsr2_promote(1440, 1024, 544, 1536, 864));
    assert(!vka_gsr2_promote(1440, 1920, 1080, 1536, 864));
    vka_sr_pair pair = {37, 100, 2};
    assert(vka_sr_matches(pair, 37, 100, 2, 2560, 1440));
    assert(vka_sr_matches(pair, 37, 100, 2, 1920, 1080));
    assert(!vka_sr_matches(pair, 38, 100, 2, 2560, 1440));
    assert(!vka_sr_matches(pair, 37, 101, 2, 2560, 1440));
    assert(!vka_sr_matches(pair, 37, 100, 3, 2560, 1440));
    assert(!vka_sr_matches(pair, 37, 100, 2, 1536, 864));
    assert(!vka_sr_matches(pair, 37, 100, 2, 3168, 1440));
    return 0;
}
