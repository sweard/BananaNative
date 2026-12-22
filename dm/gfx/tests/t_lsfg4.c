// SPDX-License-Identifier: GPL-3.0-or-later
// Exercise the actual graph and descriptor writer calls without a GPU or a
// proprietary DLL. Record image accesses between compute barriers.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "../vk_android/lsfg/lsfg_layout.h"

typedef struct { VkImage img; VkImageView view; VkExtent2D ext; int read, written, frame; } limg;
typedef struct { int pipe, bindings; } lpass;
typedef struct { int n, type; } lbind;
enum { S_UBO, S_SMP, S_TEX, S_STO };
#define VRED(...) fprintf(stderr, __VA_ARGS__)
static int g_pc, epoch, inputs, outputs, total, passes[LSFG4_LAST + 1];
static void pcache_open(void) {}
static void pcache_save(void) {}
static void pass_free(lpass *p) { *p = (lpass){0}; }
static void pass_new(int *bad, int cache, lpass *p, const lsfg_modules *m, int id, const lbind *b, int n) {
    p->pipe = id;
    for (int i = 0; i < n; i++) p->bindings += b[i].n;
}

struct lsfg_chain {
    struct lsfg4 *v4;
    int bad, nubo, samp, samp_edge, nimg;
    size_t gens, ustride;
    uint8_t *umap;
    limg images[512], *frames[2], *mip[7];
    VkExtent2D out_ext, flow_ext;
};
static limg *img_new(lsfg_chain *c, VkExtent2D e, VkFormat fmt) {
    assert(e.width && e.height && c->nimg < 512);
    limg *im = &c->images[c->nimg++];
    im->img = (VkImage)im;
    im->view = (VkImageView)im;
    im->ext = e;
    return im;
}
static void clear_image(VkCommandBuffer cb, VkImage im, VkImageLayout layout, const VkClearColorValue *v,
                        uint32_t n, const VkImageSubresourceRange *r) {
    ((limg *)im)->written = epoch;
}
static struct { PFN_vkCmdClearColorImage vkCmdClearColorImage; } vk = {clear_image};
typedef struct {
    const lpass *pass;
    int count, nr, nw;
    limg *read[13], *write[8];
    const l4_constants *ubo;
} record;
static record sets[740];
typedef struct { lsfg_chain *c; record *s; } lwriter;
static VkDescriptorSet set_new(lsfg_chain *c, const lpass *pass) {
    assert(!c->bad && total < 740);
    record *r = &sets[total++];
    *r = (record){.pass = pass};
    return (VkDescriptorSet)r;
}
static void w_begin(lwriter *w, lsfg_chain *c, VkDescriptorSet set) { *w = (lwriter){c, (record *)set}; }
static void w_ubo(lwriter *w, size_t off) { w->s->ubo = (const l4_constants *)(w->c->umap + off); w->s->count++; }
static void w_samp(lwriter *w, int sampler) { w->s->count++; }
static void w_texs(lwriter *w, limg **images, int n) {
    for (int i = 0; i < n; i++) w->s->read[i] = images[i];
    w->s->nr = n;
}
static void w_stores(lwriter *w, limg **images, int n) {
    for (int i = 0; i < n; i++) w->s->write[i] = (limg *)images[i]->view;
    w->s->nw = n;
}
static void w_end(lwriter *w) { assert(w->s->count + w->s->nr + w->s->nw == w->s->pass->bindings); }
static void cbar(VkCommandBuffer cb) { epoch++; }
static void run(VkCommandBuffer cb, const lpass *pass, VkDescriptorSet set, uint32_t x, uint32_t y) {
    const record *r = (const record *)set;
    assert(x && y && pass == r->pass);
    int id = pass->pipe;
    passes[id]++;
    for (int i = 0; i < r->nr; i++) {
        limg *im = r->read[i];
        assert(im && im->written > 0 && im->written < epoch);
        im->read = epoch;
    }
    for (int i = 0; i < r->nw; i++) {
        limg *im = r->write[i];
        assert(im && im->written < epoch && im->read < epoch);
        im->written = epoch;
        im->frame = inputs;
    }
    if (id == 401) assert(r->read[0]->frame == inputs && r->ubo->timestamp == 0.5f);
    if (id == 404) {
        assert(r->read[0]->frame == inputs - 1 && r->read[1]->frame == inputs);
        assert(r->ubo->timestamp == (float)passes[id] / (outputs + 1));
        assert(r->ubo->inverse_scale == 2.f);
    }
}
#include "../vk_android/lsfg/lsfg4.inc"

static void check(VkExtent2D flow, int levels, int capacity, int serial) {
    l4_constants data[LSFG_GENERATION_SLOTS];
    VkExtent2D ext = {2 * flow.width, 2 * flow.height};
    lsfg_chain c = {.gens = capacity, .flow_ext = flow, .out_ext = ext, .ustride = sizeof *data, .umap = (uint8_t *)data};
    VkImageView views[3] = {0};
    total = 0;
    epoch = 1;
    for (int i = 0; i < 2; i++) c.frames[i] = img_new(&c, ext, LSFG_FORMAT);
    for (int i = 0; i < capacity; i++) views[i] = img_new(&c, ext, LSFG_FORMAT)->view;
    l4_make(&c, NULL, 0.5f, views);
    assert(!c.bad && c.v4->levels == levels && total <= L4_SETS);
    if (levels == L4_LEVELS && capacity == 3) assert(total == L4_SETS);
    assert(c.mip[PROBE_MIP]->ext.width == (flow.width + 3) / 4);
    l4_clear(c.v4, NULL);
    for (inputs = 1; inputs <= 10; inputs++) {
        limg *frame = c.frames[inputs % 2];
        frame->written = ++epoch;
        frame->frame = inputs;
        cbar(NULL);
        memset(passes, 0, sizeof passes);
        l4_shared(c.v4, NULL, inputs);
        assert(passes[401] == 1 && passes[402] == (levels > 7) && passes[421] == levels);
        outputs = (inputs - 1) % (capacity + 1);
        if (!outputs) continue;
        l4_generate(c.v4, NULL, inputs, outputs, serial);
        assert(passes[405] == 2 * levels && passes[411] == 2 * (levels < 3 ? levels : 3));
        assert(passes[431] == 1 && passes[403] == 1 && passes[404] == outputs);
        for (int i = 0; i < capacity; i++) assert((((limg *)views[i])->frame == inputs) == (i < outputs));
    }
    free(c.v4);
}

int main(void) {
    for (int n = 1; n <= 3; n++) for (int serial = 0; serial <= 1; serial++) {
        check((VkExtent2D){3, 1}, 1, n, serial);
        check((VkExtent2D){1281, 720}, 8, n, serial);
        check((VkExtent2D){4096, 2160}, 10, n, serial);
    }
    puts("t_lsfg4: ok");
}
