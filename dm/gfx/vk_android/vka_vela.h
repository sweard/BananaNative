#pragma once
#include "vela/vela.h"
typedef struct {
    __typeof__(vela_upscale) *upscale;
    __typeof__(vela_interpolate_dispatch) *interpolate_dispatch;
} vka_vela_api;
const vka_vela_api *vka_vela_get(void);
