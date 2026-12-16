#pragma once
#include "vela/vela.h"
typedef struct {
    __typeof__(vela_upscale) *upscale;
    __typeof__(vela_interpolate) *interpolate;
    __typeof__(vela_interpolate_format) *interpolate_format;
    __typeof__(vela_interpolate_rife) *interpolate_rife;
    __typeof__(vela_interpolate_model) *interpolate_model;
    __typeof__(vela_interpolate_dispatch) *interpolate_dispatch;
    int mlfi_fg40;
} vka_vela_api;
const vka_vela_api *vka_vela_get(void);
