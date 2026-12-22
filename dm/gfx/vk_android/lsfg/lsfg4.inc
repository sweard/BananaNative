// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: Copyright 2025-2026 Eugenio Segala and contributors
// LSFG 4.0 graph, adapted from MAKO (118f9a7) via LSFG4-Android (96e093c4).
// Uses lsfg_chain.c's Vulkan resources and the presenter's immutable time slots.
// No Windows code runs here. Only the user's translated compute shaders run.

enum {
    L4_LEVELS = 10, L4_REFINE = 3, L4_MOTION = 13, L4_EXTRA = 6,
    // Both frame parities, all six possible (generation count, index) slots.
    L4_SETS = 2 * (2 + 6 * L4_LEVELS + 5 + 2 * (L4_MOTION * L4_LEVELS + L4_EXTRA * L4_REFINE)
                   + 1 + LSFG_GENERATION_SLOTS)
};

// DXBC registers after compaction: b0 (401 and 404), sampler mask (s0 border,
// s1 edge), sampled images, storage images. Consecutive rows start at ID 401.
typedef struct { uint8_t samplers, reads, writes; } l4_spec;
static const l4_spec l4_specs[] = {
    {2,1,8}, {2,1,3}, {3,4,2}, {3,13,1},    // 401..404
    {3,9,3}, {1,3,4}, {1,4,4}, {1,4,4}, {1,4,4}, {3,5,1},  // 405..410
    {3,9,4}, {1,4,4}, {1,4,4}, {1,4,4}, {3,5,1},           // 411..415
    {1,1,2}, {1,2,2}, {1,4,2}, {1,2,4}, {1,6,4}, {1,4,4},  // 416..421
    {3,10,2}, {1,2,2}, {1,2,2}, {1,2,2}, {3,4,2},          // 422..426
    {1,4,2}, {1,3,2}, {1,2,2}, {1,2,2}, {1,2,2}, {2,4,4}   // 427..432
};
_Static_assert(sizeof l4_specs / sizeof *l4_specs == LSFG4_COUNT, "LSFG 4 layouts");

static lpass l4_passes[LSFG4_COUNT];
static int l4_pipelines(const lsfg_modules *mods) {
    if (l4_passes[0].pipe) return 1;
    pcache_open();
    int bad = 0;
    for (int i = 0; i < LSFG4_COUNT; i++) {
        const int id = LSFG4_FIRST + i;
        l4_spec s = l4_specs[i];
        const lbind b[] = {{id == 401 || id == 404, S_UBO}, {s.samplers == 3 ? 2 : 1, S_SMP},
                           {s.reads, S_TEX}, {s.writes, S_STO}};
        pass_new(&bad, g_pc, &l4_passes[i], mods, id, b, 4);
        if (bad) {
            for (int j = 0; j <= i; j++) pass_free(&l4_passes[j]);
            return 0;
        }
    }
    pcache_save();
    return 1;
}

typedef struct { const lpass *pass; VkDescriptorSet set; VkExtent2D grid; } l4_job;
typedef struct {
    l4_job copy, deep, features[6][L4_LEVELS], ui[5];
    l4_job motion[L4_LEVELS][L4_MOTION + L4_EXTRA][2];
    l4_job occlusion, synth[LSFG_GENERATION_SLOTS];
} l4_plan;

struct lsfg4 {
    int levels;
    l4_plan plan[2];
    limg *zero, *history, *mask;
};

// Temporary during construction. The images themselves belong to c->imgs.
typedef struct {
    limg *copy[2], *pyramid[L4_LEVELS], *global[2][2], *feature[2][L4_LEVELS][4];
    limg *scratch[2][L4_LEVELS + 2][8];
    limg *motion[2][L4_LEVELS + 1], *refined[2][L4_LEVELS + 1], *blend[2][L4_LEVELS + 1][2];
    limg *tail[2], *sink[2][2];
    VkExtent2D e[L4_LEVELS + 3];
} l4_images;

static VkExtent2D l4_grid(VkExtent2D e, int x, int y) {
    return (VkExtent2D){(e.width + x - 1) / x, (e.height + y - 1) / y};
}

static l4_job l4_bind(lsfg_chain *c, int id, VkExtent2D grid, limg **in, size_t nr, limg **out, size_t nw, size_t slot) {
    const lpass *pass = &l4_passes[id - LSFG4_FIRST];
    l4_spec spec = l4_specs[id - LSFG4_FIRST];
    if (nr != spec.reads || nw != spec.writes) { VRED("lsfg4: invalid layout for %d", id); c->bad = 1; }
    VkDescriptorSet set = set_new(c, pass);
    if (c->bad) return (l4_job){0};
    lwriter w;
    w_begin(&w, c, set);
    if (id == 401 || id == 404) w_ubo(&w, slot * c->ustride);
    if (spec.samplers & 1) w_samp(&w, c->samp);
    if (spec.samplers & 2) w_samp(&w, c->samp_edge);
    w_texs(&w, in, (int)nr);
    w_stores(&w, out, (int)nw);
    w_end(&w);
    return (l4_job){pass, set, grid};
}

#define L4_IMAGES(...) ((limg *[]){__VA_ARGS__})
#define L4_PAIR(a) (a)[0], (a)[1]
#define L4_FOUR(a) L4_PAIR(a), (a)[2], (a)[3]
#define L4_BIND(id, grid, in, out) l4_bind(c, id, grid, in, sizeof(in) / sizeof(limg *), out, sizeof(out) / sizeof(limg *), 0)

static void l4_plan_make(lsfg_chain *c, l4_images *a, int p, VkImageView *out_views) {
    struct lsfg4 *g = c->v4;
    l4_plan *plan = &g->plan[p];
    int q = 1 - p;
    limg **pyr = a->pyramid;
    plan->copy = L4_BIND(401, l4_grid(c->out_ext, 64, 64), L4_IMAGES(c->frames[p]),
                         L4_IMAGES(a->copy[p], L4_FOUR(pyr), pyr[4], pyr[5], pyr[6]));
    if (g->levels > 7)
        plan->deep = L4_BIND(402, l4_grid(c->flow_ext, 512, 512), L4_IMAGES(pyr[6]), L4_IMAGES(pyr[7], pyr[8], pyr[9]));

    for (int l = 0; l < g->levels; l++) {
        // Backward motion starts only after all feature levels have finished.
        limg **hi = a->scratch[0][l], **lo = a->scratch[1][l + 1];
        limg **edges = l ? hi + 4 : a->global[p];
        VkExtent2D h = l4_grid(a->e[l + 1], 8, 8), b = l4_grid(a->e[l + 2], 8, 8);
        plan->features[0][l] = L4_BIND(416, h, L4_IMAGES(pyr[l]), L4_IMAGES(L4_PAIR(hi)));
        plan->features[1][l] = L4_BIND(417, h, L4_IMAGES(L4_PAIR(hi)), L4_IMAGES(L4_PAIR(hi + 2)));
        plan->features[2][l] = L4_BIND(418, h, L4_IMAGES(L4_FOUR(hi)), L4_IMAGES(L4_PAIR(edges)));
        plan->features[3][l] = L4_BIND(419, b, L4_IMAGES(L4_PAIR(edges)), L4_IMAGES(L4_FOUR(lo)));
        plan->features[4][l] = L4_BIND(420, b, L4_IMAGES(L4_PAIR(edges), L4_FOUR(lo)), L4_IMAGES(L4_FOUR(lo + 4)));
        plan->features[5][l] = L4_BIND(421, b, L4_IMAGES(L4_FOUR(lo + 4)), L4_IMAGES(L4_FOUR(a->feature[p][l])));
    }

    limg **x = a->scratch[0][0], **y = a->scratch[0][1];
    VkExtent2D half = l4_grid(a->e[1], 8, 8), quarter = l4_grid(a->e[2], 8, 8);
    plan->ui[0] = L4_BIND(427, half, L4_IMAGES(L4_PAIR(a->global[q]), L4_PAIR(a->global[p])), L4_IMAGES(L4_PAIR(x)));
    plan->ui[1] = L4_BIND(428, quarter, L4_IMAGES(L4_PAIR(x), g->history), L4_IMAGES(L4_PAIR(y + 2)));
    plan->ui[2] = L4_BIND(429, quarter, L4_IMAGES(L4_PAIR(y + 2)), L4_IMAGES(L4_PAIR(y)));
    plan->ui[3] = L4_BIND(430, quarter, L4_IMAGES(L4_PAIR(y)), L4_IMAGES(L4_PAIR(y + 2)));
    plan->ui[4] = L4_BIND(431, half, L4_IMAGES(L4_PAIR(y + 2)), L4_IMAGES(g->mask, g->history));

    for (int l = g->levels - 1; l >= 0; l--) for (int d = 0; d < 2; d++) {
        limg **prev = a->feature[q ^ d][l], **cur = a->feature[p ^ d][l];
        limg **up = a->scratch[d][l + 1], **down = a->scratch[d][l + 2];
        limg **motion = a->motion[d], **refined = a->refined[d];
        VkExtent2D u = l4_grid(a->e[l + 2], 8, 4), v = l4_grid(a->e[l + 3], 8, 4);
        int k = 0;
#define L4_STEP(id, grid, in, out) plan->motion[l][k++][d] = L4_BIND(id, grid, in, out)
        L4_STEP(405, u, L4_IMAGES(L4_FOUR(prev), L4_FOUR(cur), motion[l + 1]), L4_IMAGES(L4_PAIR(up), up[2]));
        L4_STEP(406, v, L4_IMAGES(L4_PAIR(up), up[2]), L4_IMAGES(L4_FOUR(down)));
        L4_STEP(407, v, L4_IMAGES(L4_FOUR(down)), L4_IMAGES(L4_FOUR(down + 4)));
        L4_STEP(408, v, L4_IMAGES(L4_FOUR(down + 4)), L4_IMAGES(L4_FOUR(down)));
        L4_STEP(409, v, L4_IMAGES(L4_FOUR(down)), L4_IMAGES(L4_FOUR(down + 4)));
        L4_STEP(432, u, L4_IMAGES(L4_FOUR(down + 4)), L4_IMAGES(L4_FOUR(up)));
        L4_STEP(410, u, L4_IMAGES(L4_FOUR(up), motion[l + 1]), L4_IMAGES(motion[l]));
        if (l < L4_REFINE) {
            L4_STEP(411, u, L4_IMAGES(L4_FOUR(prev), L4_FOUR(cur), refined[l + 1]), L4_IMAGES(L4_FOUR(up)));
            L4_STEP(412, v, L4_IMAGES(L4_FOUR(up)), L4_IMAGES(L4_FOUR(down)));
            L4_STEP(413, v, L4_IMAGES(L4_FOUR(down)), L4_IMAGES(L4_FOUR(down + 4)));
            L4_STEP(414, v, L4_IMAGES(L4_FOUR(down + 4)), L4_IMAGES(L4_FOUR(down)));
            L4_STEP(432, u, L4_IMAGES(L4_FOUR(down)), L4_IMAGES(L4_FOUR(up)));
            L4_STEP(415, u, L4_IMAGES(L4_FOUR(up), refined[l + 1]), L4_IMAGES(refined[l]));
        }
        L4_STEP(422, u, L4_IMAGES(L4_FOUR(prev), L4_FOUR(cur), motion[l], refined[l]), L4_IMAGES(L4_PAIR(up)));
        L4_STEP(423, v, L4_IMAGES(L4_PAIR(up)), L4_IMAGES(L4_PAIR(down)));
        L4_STEP(424, v, L4_IMAGES(L4_PAIR(down)), L4_IMAGES(L4_PAIR(down + 2)));
        L4_STEP(425, v, L4_IMAGES(L4_PAIR(down + 2)), L4_IMAGES(L4_PAIR(down)));
        L4_STEP(432, u, L4_IMAGES(L4_PAIR(down), g->zero, g->zero), L4_IMAGES(L4_PAIR(up), L4_PAIR(a->sink[d])));
        L4_STEP(426, u, L4_IMAGES(L4_PAIR(up), L4_PAIR(a->blend[d][l + 1])), L4_IMAGES(L4_PAIR(a->blend[d][l])));
#undef L4_STEP
    }
    plan->occlusion = L4_BIND(403, l4_grid(c->out_ext, 64, 64),
        L4_IMAGES(a->refined[0][0], a->refined[1][0], a->blend[0][0][1], a->blend[1][0][1]), L4_IMAGES(L4_PAIR(a->tail)));
    for (size_t i = 0; i < LSFG_GENERATION_SLOTS && slot_count(i) <= c->gens; i++) {
        limg out = {.view = out_views[slot_gen(i)]};
        limg *in[] = {a->copy[q], a->copy[p], a->motion[0][0], a->motion[1][0], a->refined[0][0], a->refined[1][0],
                      a->blend[0][0][0], a->blend[1][0][0], a->blend[0][0][1], a->blend[1][0][1], L4_PAIR(a->tail), g->mask};
        plan->synth[i] = l4_bind(c, 404, l4_grid(c->out_ext, 16, 16), in, sizeof in / sizeof *in, L4_IMAGES(&out), 1, i);
    }
}
#undef L4_BIND
#undef L4_FOUR
#undef L4_PAIR
#undef L4_IMAGES

static void l4_make(lsfg_chain *c, const lsfg_modules *mods, float scale, VkImageView *views) {
    if (!l4_pipelines(mods)) { c->bad = 1; return; }
    struct lsfg4 *g = c->v4 = calloc(1, sizeof *g);
    if (!g) { c->bad = 1; return; }
    l4_images a = {0};
    a.e[0] = c->flow_ext;
    for (int l = 1; l <= L4_LEVELS + 2; l++) a.e[l] = halve(a.e[l - 1]);
    int n = L4_LEVELS;
    while (n > 1 && (a.e[n + 1].width < 2 || a.e[n + 1].height < 2)) n--;
    g->levels = n;
    // Even a short pyramid needs distinct stores for all outputs of 401/402.
    for (int l = 0; l < (n > 7 ? 10 : 7); l++) a.pyramid[l] = img_new(c, a.e[l], LSFG_FORMAT);
    c->mip[0] = a.pyramid[0];
    c->mip[PROBE_MIP] = a.pyramid[PROBE_MIP];
    g->zero = img_new(c, a.e[2], LSFG_FORMAT);
    g->mask = img_new(c, a.e[1], VK_FORMAT_R8_UNORM);
    g->history = img_new(c, a.e[1], VK_FORMAT_R16_SFLOAT);
    for (int d = 0; d < 2; d++) {
        a.copy[d] = img_new(c, c->out_ext, LSFG_FORMAT);
        a.tail[d] = img_new(c, a.e[2], VK_FORMAT_R16_SFLOAT);
        for (int i = 0; i < 2; i++) {
            a.global[d][i] = img_new(c, a.e[1], LSFG_FORMAT);
            a.sink[d][i] = img_new(c, a.e[2], LSFG_FORMAT);
        }
        for (int l = d; l < n + 2; l++)
            for (int k = 0; k < (l ? 8 : 4); k++) a.scratch[d][l][k] = img_new(c, a.e[l + 1], LSFG_FORMAT);
        // At the coarsest level there is no previous estimate. The blend
        // stages also sample zero outside the three refined levels.
        a.motion[d][n] = a.blend[d][n][0] = a.blend[d][n][1] = a.refined[d][n] = g->zero;
        for (int l = 0; l < n; l++) {
            VkExtent2D e = a.e[l + 2];
            for (int k = 0; k < 4; k++) a.feature[d][l][k] = img_new(c, e, LSFG_FORMAT);
            a.motion[d][l] = img_new(c, e, VK_FORMAT_R16G16_SFLOAT);
            a.refined[d][l] = l < L4_REFINE ? img_new(c, e, VK_FORMAT_R16G16_SFLOAT) : g->zero;
            for (int k = 0; k < 2; k++) a.blend[d][l][k] = img_new(c, e, VK_FORMAT_R16_SFLOAT);
        }
    }
    if (c->bad) return;
    // Slot zero doubles as the copy constants. All slots stay immutable while
    // submissions are in flight, even when the pacer changes the multiplier.
    for (size_t i = 0; i < LSFG_GENERATION_SLOTS && slot_count(i) <= c->gens; i++) {
        l4_constants k = {.inverse_scale = 1.f / scale, .timestamp = slot_timestamp(i)};
        memcpy(c->umap + i * c->ustride, &k, sizeof k);
        c->nubo++;
    }
    for (int p = 0; p < 2 && !c->bad; p++) l4_plan_make(c, &a, p, views);
}

static void l4_clear(const struct lsfg4 *g, VkCommandBuffer cb) {
    const VkClearColorValue zero = {0};
    const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vk.vkCmdClearColorImage(cb, g->zero->img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
    vk.vkCmdClearColorImage(cb, g->history->img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
}

static void l4_run(VkCommandBuffer cb, const l4_job *j) {
    run(cb, j->pass, j->set, j->grid.width, j->grid.height);
}

static void l4_shared(struct lsfg4 *g, VkCommandBuffer cb, uint64_t count) {
    const l4_plan *p = &g->plan[count % 2];
    l4_run(cb, &p->copy);
    if (g->levels > 7) { cbar(cb); l4_run(cb, &p->deep); }
    for (int k = 0; k < 6; k++) {
        cbar(cb);
        for (int l = 0; l < g->levels; l++) l4_run(cb, &p->features[k][l]);
    }
}

static void l4_generate(struct lsfg4 *g, VkCommandBuffer cb, uint64_t count, size_t ngen, int serial) {
    const l4_plan *p = &g->plan[count % 2];
    for (int k = 0; k < 5; k++) { cbar(cb); l4_run(cb, &p->ui[k]); }
    // Independent directions within a step. Finish all reads of coarser
    // estimates before their scratch images are reused by the next level.
    for (int l = g->levels - 1; l >= 0; l--) {
        int steps = L4_MOTION + (l < L4_REFINE ? L4_EXTRA : 0);
        for (int k = 0; k < steps; k++) {
            cbar(cb);
            l4_run(cb, &p->motion[l][k][0]);
            if (serial) cbar(cb);
            l4_run(cb, &p->motion[l][k][1]);
        }
    }
    cbar(cb);
    l4_run(cb, &p->occlusion);
    for (size_t i = 0; i < ngen; i++) {
        if (!i || serial) cbar(cb);
        l4_run(cb, &p->synth[gen_slot(ngen, i)]);
    }
}
