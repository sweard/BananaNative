// Where the game's picture lands on the display (vka_present.c present_one), pure so tests/t_android_input.c checks it with the launcher's twin (PictureFit.rect).
// Fit (the default) keeps the crop's aspect ratio at the largest size that fits; stretch (DM_VK_STRETCH=1, Game settings › Display) fills the whole display, so a
// 16:9 picture on a 4:3 or a 20:9 screen is drawn wider or taller than it is. size_pct (DM_VK_PICTURE_SIZE, the in-game panel's Picture size: 50..100, 100 the
// default) then shrinks that rectangle about its own aspect, and the result sits at (place_x, place_y) of the free space in 1/10000 (nxhost_picture_place: 5000 centred)
#pragma once
#include <stdint.h>

static inline int vka_fit_size(int pct) { return pct <= 0 || pct > 100 ? 100 : pct < 50 ? 50 : pct; }

static inline void vka_fit_rect(int ew, int eh, int cw, int ch, int stretch, int size_pct, int place_x, int place_y, int r[4]) {
    if (cw <= 0) cw = 1;
    if (ch <= 0) ch = 1;
    int pct = vka_fit_size(size_pct), dw, dh;
    if (stretch) { dw = ew; dh = eh; }
    else {
        double s = (double)ew / cw < (double)eh / ch ? (double)ew / cw : (double)eh / ch;
        dw = (int)(cw * s + 0.5); dh = (int)(ch * s + 0.5);
        if (dw > ew) dw = ew;
        if (dh > eh) dh = eh;
    }
    if (pct < 100) { dw = (int)((long)dw * pct / 100); dh = (int)((long)dh * pct / 100); }
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    r[0] = (int)((long)(ew - dw) * place_x / 10000); r[1] = (int)((long)(eh - dh) * place_y / 10000); r[2] = dw; r[3] = dh;
}

// The final spatial pass can write a smaller rectangle when its destination goes to the display.
// Learn that relationship from actual presents, per image (including aliases). Never infer it
// from resolution alone: a similarly sized intermediate may still be sampled at guest coordinates.
typedef struct { int x, y, w, h, dw, dh; } vka_fit_map;
typedef struct {
    vka_fit_map window;
    uint64_t seen, written;
    int spatial_w, spatial_h, via_copy;
} vka_fit_state;

static inline int vka_fit_matches(const vka_fit_map *m, const int rc[4]) {
    return m->x == rc[0] && m->y == rc[1] && m->w == rc[2] && m->h == rc[3];
}
// Four rotations of a four-buffer window. Relearn any older association before reusing it.
static inline int vka_fit_recent(const vka_fit_state *s, uint64_t frame) { return frame - s->seen <= 16; }
// Output only. The input rectangle, temporal history and all guest texture descriptions stay intact.
static inline int vka_fit_plan(const vka_fit_state *s, uint64_t frame, const int rc[4], int pw, int ph, vka_fit_map *out) {
    if (!vka_fit_matches(&s->window, rc) || !vka_fit_recent(s, frame) || pw <= 0 || ph <= 0 ||
        rc[2] <= 0 || rc[3] <= 0 || (pw >= rc[2] && ph >= rc[3])) return 0;
    *out = s->window;
    out->dw = pw < rc[2] ? pw : rc[2];
    out->dh = ph < rc[3] ? ph : rc[3];
    return 1;
}
static inline int vka_fit_active(const vka_fit_state *s, uint64_t frame) {
    return s->window.dw && s->written == frame;
}
static inline void vka_fit_written(vka_fit_state *s, uint64_t frame, const int rc[4], const vka_fit_map *map) {
    if (map->dw) s->window = *map;
    else s->window.dw = s->window.dh = 0;
    s->written = frame;
    s->spatial_w = rc[0] || rc[1] ? 0 : map->dw ? map->w : rc[2];
    s->spatial_h = map->dw ? map->h : rc[3];
}
// Some games write the spatial pass to a separate target and copy it 1:1 to a rotating
// window. Learn only an exact, same-frame copy to an already presented rectangle. No chains.
static inline int vka_fit_copy(vka_fit_state *src, vka_fit_state *dst, uint64_t frame, int w, int h) {
    const int rect[4] = {0, 0, w, h};
    if (dst->via_copy || !vka_fit_matches(&dst->window, rect) || !vka_fit_recent(dst, frame) ||
        src->written != frame || src->spatial_w != w || src->spatial_h != h) return 0;
    if (!src->via_copy && src->window.w) return 0;
    src->seen = frame;
    src->via_copy = 1;
    if (!vka_fit_active(src, frame)) {
        src->window = (vka_fit_map){0, 0, w, h, 0, 0};
        return 0;
    }
    dst->window = src->window;
    dst->written = frame;
    return 1;
}
// Transfer this frame's physical crop to the present queue before the image can be reused.
static inline int vka_fit_present(vka_fit_state *s, uint64_t frame, int rc[4]) {
    int active = vka_fit_active(s, frame) && vka_fit_matches(&s->window, rc);
    vka_fit_map old = s->window;
    s->window = (vka_fit_map){rc[0], rc[1], rc[2], rc[3], 0, 0};
    s->seen = frame;
    s->via_copy = 0;
    if (active) { rc[2] = old.dw; rc[3] = old.dh; }
    return active;
}
// Round shared edges once, not an offset and a width separately. Clip to the displayed part.
static inline uint32_t vka_fit_edge(int64_t x, int origin, int extent, int dst) {
    x -= origin;
    return origin + (x <= 0 ? 0 : x >= extent ? dst : (x * dst + extent / 2) / extent);
}
