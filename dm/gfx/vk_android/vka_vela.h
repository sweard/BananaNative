#pragma once
#include "vela/vela.h"
typedef struct {
    __typeof__(vela_upscale) *upscale;
    __typeof__(vela_interpolate_dispatch) *interpolate_dispatch;
    __typeof__(vela_upscale_timed) *upscale_timed;
    __typeof__(vela_interpolate_scheduled) *interpolate_scheduled;
    __typeof__(vela_extrapolate) *extrapolate;
} vka_vela_api;
const vka_vela_api *vka_vela_get(void);
VelaSrTiming *vka_part_sr(void);
