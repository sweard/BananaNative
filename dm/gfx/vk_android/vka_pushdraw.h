// Push-descriptor policy for layouts recorded on the submission command buffer
// (vka_draw.c, vka_pso.c, vka_memu.c, and replay-internal helpers).
// Plain C with no Vulkan types so dm/host/tests/t_android_pushdraw.c builds anywhere.
#ifndef VKA_PUSHDRAW_H
#define VKA_PUSHDRAW_H
#include <stdint.h>

enum { VKPD_MAX_WRITES = 32 };

// Decide whether a set-0 layout of ndesc bindings uses push descriptors.
// env_push_draw: -1 when DM_VK_PUSH_DRAW is unset, 0 when off, 1 when on.
static inline int vkpd_use_push(int has_push_ext, uint32_t max_push, uint32_t ndesc,
                                int qcom_old, int env_push_draw) {
    if (!has_push_ext || ndesc > max_push) return 0;
    if (env_push_draw >= 0) return env_push_draw != 0;
    return !qcom_old;
}
#endif
