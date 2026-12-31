// Portable unit test for dm/gfx/vk_android/vka_pushdraw.h.
#include <stdint.h>
#include <stdio.h>
#include "../../gfx/vk_android/vka_pushdraw.h"

int main(void) {
    const struct {
        const char *name;
        int has_push;
        uint32_t max_push, ndesc;
        int qcom_old, env, want;
    } cases[] = {
        {"default modern/Turnip", 1, 32, 6, 0, -1, 1},
        {"default qcom_old disables pushes", 1, 32, 1, 1, -1, 0},
        {"default qcom_old 6 bindings (DLSS)", 1, 32, 6, 1, -1, 0},
        {"default qcom_old 15 bindings (FSR3)", 1, 32, 15, 1, -1, 0},
        {"env=0 overrides modern", 1, 32, 2, 0, 0, 0},
        {"env=1 overrides qcom_old", 1, 32, 6, 1, 1, 1},
        {"missing ext overrides env=1", 0, 32, 1, 0, 1, 0},
        {"missing ext on qcom_old", 0, 32, 1, 1, -1, 0},
        {"zero descriptors allowed", 1, 32, 0, 0, -1, 1},
        {"exact max_push allowed", 1, 15, 15, 0, -1, 1},
        {"over max_push falls back to set", 1, 12, 15, 0, -1, 0},
        {"over max_push overrides env=1", 1, 12, 15, 0, 1, 0},
        {"env nonzero treated as on", 1, 32, 3, 1, 2, 1},
    };
    unsigned fails = 0;
    const size_t n = sizeof cases / sizeof *cases;
    for (size_t i = 0; i < n; i++) {
        int got = vkpd_use_push(cases[i].has_push, cases[i].max_push,
                                cases[i].ndesc, cases[i].qcom_old, cases[i].env);
        if (got != cases[i].want) {
            printf("FAIL %s: got %d, want %d\n", cases[i].name, got, cases[i].want);
            fails++;
        }
    }
    if (!fails) printf("t_android_pushdraw: ok (%zu cases)\n", n);
    return fails != 0;
}
