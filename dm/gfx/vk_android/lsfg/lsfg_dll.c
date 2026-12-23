// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2025 lsfg-vk
// SPDX-License-Identifier: GPL-3.0-or-later

#include "lsfg.h"
#include "plat/plat.h"
#include "lsfg_dxbc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DOS_MAGIC 0x5A4Du
#define PE_SIGNATURE 0x00004550u
#define PE32_MAGIC 0x010Bu
#define PE32_PLUS_MAGIC 0x020Bu
#define DOS_LFANEW_OFFSET 0x3C
#define COFF_HEADER_SIZE 20
#define OPTIONAL_HEADER_SIZE_OFFSET 16
#define SECTION_HEADER_SIZE 40
#define DATA_DIRECTORY_ENTRY_SIZE 8
#define DATA_DIRECTORY_OFFSET_PE32 96
#define DATA_DIRECTORY_OFFSET_PE32_PLUS 112
#define RESOURCE_DATA_DIRECTORY_INDEX 2
#define RESOURCE_DIRECTORY_SIZE 16
#define RESOURCE_NAMED_COUNT_OFFSET 12
#define RESOURCE_ID_COUNT_OFFSET 14
#define RESOURCE_ENTRY_SIZE 8
#define RESOURCE_SUBDIRECTORY_FLAG 0x80000000u
#define RESOURCE_TYPE_RCDATA 10
#define SPIRV_MAGIC 0x07230203u
#define DXBC_MAGIC 0x43425844u

typedef struct { const uint8_t *p; size_t n; } img_t;
typedef struct { uint32_t va, vsize, raw, rsize; } section_t;

static int rd16(const img_t *im, size_t off, uint16_t *v) { if (off > im->n || im->n - off < 2) return 0; memcpy(v, im->p + off, 2); return 1; }
static int rd32(const img_t *im, size_t off, uint32_t *v) { if (off > im->n || im->n - off < 4) return 0; memcpy(v, im->p + off, 4); return 1; }

static const uint32_t *ids_all(int *n) {   // the performance set
    static uint32_t ids[LSFG_NMODULES]; static int k;
    if (!k) { ids[k++] = LSFG_SH_MIPMAPS; ids[k++] = LSFG_SH_GENERATE; for (uint32_t id = 280; id <= 302; id++) ids[k++] = id; }
    *n = k; return ids;
}
enum { QUALITY_FIRST = 280 - LSFG_QUALITY_DELTA, QUALITY_LAST = 302 - LSFG_QUALITY_DELTA };   // the quality set's own modules (257..279)

static size_t rva_to_off(const section_t *s, int ns, uint32_t rva, int *ok) {
    for (int i = 0; i < ns; i++) {
        uint32_t span = s[i].vsize > s[i].rsize ? s[i].vsize : s[i].rsize;
        if (!span || rva < s[i].va) continue;
        uint32_t rel = rva - s[i].va;
        if (rel < span) { *ok = 1; return (size_t)s[i].raw + rel; }
    }
    *ok = 0; return 0;
}

// The RCDATA leaves by name ID: found[id] = the first language's data
typedef struct { uint32_t id; const uint8_t *p; size_t n; } res_t;
static int is_spirv(const uint8_t *p, size_t n) { uint32_t m; if (n < 20 || n % 4) return 0; memcpy(&m, p, 4); return m == SPIRV_MAGIC; }
static const res_t *res_find(const res_t *res, int nres, uint32_t id) {   // module id's native-FP16 twin
    for (int j = 0; j < nres; j++) if (res[j].id == id + LSFG_NATIVE_FP16_OFFSET && is_spirv(res[j].p, res[j].n)) return &res[j];
    return NULL;
}
static int is_dxbc(const uint8_t *p, size_t n) { uint32_t m; if (n < 4) return 0; memcpy(&m, p, 4); return m == DXBC_MAGIC; }
static const res_t *res_exact(const res_t *res, int nres, uint32_t id) {
    for (int j = 0; j < nres; j++) if (res[j].id == id) return &res[j];
    return NULL;
}
// Lossless Scaling 3: native FP16 SPIR-V at id + 49. Lossless Scaling 4 (LSFG 4): DXBC at the base id itself, translated on load (dm/gfx/vk_android/lsfg/dxbc)
static const res_t *res_shader(const res_t *res, int nres, uint32_t id) {
    const res_t *n = res_find(res, nres, id);
    if (n) return n;
    const res_t *d = res_exact(res, nres, id);
    return d && is_dxbc(d->p, d->n) ? d : NULL;
}
static int res_dir(const img_t *im, size_t dir, uint32_t (*ent)[2], int max) {
    uint16_t nn, ni; if (!rd16(im, dir + RESOURCE_NAMED_COUNT_OFFSET, &nn) || !rd16(im, dir + RESOURCE_ID_COUNT_OFFSET, &ni)) return -1;
    int t = nn + ni; if (t > max) t = max;
    for (int i = 0; i < t; i++) { size_t o = dir + RESOURCE_DIRECTORY_SIZE + (size_t)i * RESOURCE_ENTRY_SIZE; if (!rd32(im, o, &ent[i][0]) || !rd32(im, o + 4, &ent[i][1])) return -1; }
    return t;
}
static int collect_rcdata(const img_t *im, const section_t *sec, int ns, size_t base, res_t *out, int max) {
    static uint32_t te[4096][2], ne[4096][2], le[64][2];
    int nt = res_dir(im, base, te, 4096), k = 0; if (nt < 0) return -1;
    for (int a = 0; a < nt; a++) {
        if ((te[a][0] & RESOURCE_SUBDIRECTORY_FLAG) || te[a][0] != RESOURCE_TYPE_RCDATA || !(te[a][1] & RESOURCE_SUBDIRECTORY_FLAG)) continue;
        int nn = res_dir(im, base + (te[a][1] & ~RESOURCE_SUBDIRECTORY_FLAG), ne, 4096); if (nn < 0) return -1;
        for (int b = 0; b < nn; b++) {
            if ((ne[b][0] & RESOURCE_SUBDIRECTORY_FLAG) || !(ne[b][1] & RESOURCE_SUBDIRECTORY_FLAG)) continue;
            int nl = res_dir(im, base + (ne[b][1] & ~RESOURCE_SUBDIRECTORY_FLAG), le, 64); if (nl < 0) return -1;
            for (int c = 0; c < nl; c++) {
                if (le[c][1] & RESOURCE_SUBDIRECTORY_FLAG) continue;
                size_t leaf = base + le[c][1]; uint32_t rva, sz; int ok;
                if (!rd32(im, leaf, &rva) || !rd32(im, leaf + 4, &sz) || !sz) continue;
                size_t off = rva_to_off(sec, ns, rva, &ok);
                if (!ok || off > im->n || im->n - off < sz) continue;
                if (k < max) out[k++] = (res_t){ne[b][0], im->p + off, sz};
                break;
            }
        }
    }
    return k;
}


// The bindings in (set, binding) order become 0, 1, 2, ...: each pass's set layout is the list of its descriptors in that order (lsfg_chain.c)
typedef struct { uint32_t set, binding; size_t lit; } slot_t;
static int slot_cmp(const void *a, const void *b) {
    const slot_t *x = a, *y = b;
    if (x->set != y->set) return x->set < y->set ? -1 : 1;
    if (x->binding != y->binding) return x->binding < y->binding ? -1 : 1;
    return x->lit < y->lit ? -1 : x->lit > y->lit;   // stable
}
static void renumber(uint32_t *w, size_t nw) {
    enum { MAXS = 256 };
    slot_t s[MAXS]; int n = 0;
    struct { uint32_t id, set; } sets[MAXS]; int nsets = 0;
    for (size_t o = 5; o + 1 <= nw;) {
        uint32_t len = w[o] >> 16, op = w[o] & 0xffff;
        if (!len || o + len > nw) return;
        if (op == 54) break;   // OpFunction: no decorations after it
        if (op == 71 && len >= 4) {   // OpDecorate
            if (w[o + 2] == 34 && nsets < MAXS) { sets[nsets].id = w[o + 1]; sets[nsets++].set = w[o + 3]; }   // DescriptorSet
            else if (w[o + 2] == 33 && n < MAXS) s[n++] = (slot_t){0, w[o + 3], o + 3};                         // Binding
        }
        o += len;
    }
    for (int i = 0; i < n; i++) { uint32_t id = w[s[i].lit - 2]; for (int j = 0; j < nsets; j++) if (sets[j].id == id) { s[i].set = sets[j].set; break; } }
    qsort(s, (size_t)n, sizeof *s, slot_cmp);
    for (int i = 0; i < n; i++) w[s[i].lit] = (uint32_t)i;
}

static int read_file(const char *path, uint8_t **out, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return LSFG_NOT_INSTALLED;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return LSFG_UNREADABLE; }
    uint8_t *b = malloc((size_t)sz);
    if (!b || fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); fclose(f); return LSFG_UNREADABLE; }
    fclose(f); *out = b; *n = (size_t)sz; return LSFG_OK;
}

// The graph depends on the register layout, dispatch geometry and constants
// of this specific shader set. Identify the resources, not the enclosing PE
// (timestamps, signatures and unrelated resources can differ). Never feed an
// unknown shader set to the fixed LSFG 4 graph.
static int lsfg4_find(const res_t *res, int n, const res_t **shaders) {
    static const uint8_t known[32] = {
        0x35,0x14,0xa3,0xdb,0x9a,0xf6,0xe1,0x82,0x75,0x76,0x0f,0xe1,0x50,0x42,0x3f,0x19,
        0x09,0x13,0x78,0x24,0x45,0xcc,0x13,0xe6,0xcb,0xba,0x94,0x98,0xde,0x35,0x98,0x05
    };
    for (int i = 0; i < n; i++) {
        if (res[i].id < LSFG4_FIRST || res[i].id > LSFG4_LAST) continue;
        unsigned k = res[i].id - LSFG4_FIRST;
        if (shaders[k] || res[i].n < 32 || res[i].n > (1u << 20) || memcmp(res[i].p, "DXBC", 4)) return LSFG_UNKNOWN_REVISION;
        shaders[k] = &res[i];
    }
    for (int i = 0; i < LSFG4_COUNT; i++) if (!shaders[i]) return LSFG_MISSING_SHADERS;
    plat_sha256_t ctx; uint8_t digest[32];
    plat_sha256_init(&ctx);
    for (int i = 0; i < LSFG4_COUNT; i++) {
        uint32_t size = (uint32_t)shaders[i]->n;   // LE32 length followed by bytecode, ascending ID
        plat_sha256_update(&ctx, &size, sizeof size);
        plat_sha256_update(&ctx, shaders[i]->p, size);
    }
    plat_sha256_final(digest, &ctx);
    return memcmp(digest, known, sizeof known) ? LSFG_UNKNOWN_REVISION : LSFG_OK;
}

static int parse(const img_t *im, res_t *res, int *nres, const res_t **shaders) {
    uint16_t dos; uint32_t pe, sig;
    if (!rd16(im, 0, &dos) || dos != DOS_MAGIC || !rd32(im, DOS_LFANEW_OFFSET, &pe) || !rd32(im, pe, &sig) || sig != PE_SIGNATURE) return LSFG_NOT_PE;
    size_t opt = (size_t)pe + 4 + COFF_HEADER_SIZE; uint16_t om, nsec, osz;
    if (!rd16(im, opt, &om) || (om != PE32_MAGIC && om != PE32_PLUS_MAGIC)) return LSFG_NOT_PE;
    size_t dd = opt + (om == PE32_MAGIC ? DATA_DIRECTORY_OFFSET_PE32 : DATA_DIRECTORY_OFFSET_PE32_PLUS);
    if (!rd16(im, (size_t)pe + 4 + 2, &nsec) || !rd16(im, (size_t)pe + 4 + OPTIONAL_HEADER_SIZE_OFFSET, &osz)) return LSFG_NOT_PE;
    section_t sec[96]; int ns = nsec > 96 ? 96 : nsec;
    size_t tab = (size_t)pe + 4 + COFF_HEADER_SIZE + osz;
    for (int i = 0; i < ns; i++) {
        size_t o = tab + (size_t)i * SECTION_HEADER_SIZE;
        if (!rd32(im, o + 8, &sec[i].vsize) || !rd32(im, o + 12, &sec[i].va) || !rd32(im, o + 16, &sec[i].rsize) || !rd32(im, o + 20, &sec[i].raw)) return LSFG_NOT_PE;
    }
    uint32_t rrva; if (!rd32(im, dd + RESOURCE_DATA_DIRECTORY_INDEX * DATA_DIRECTORY_ENTRY_SIZE, &rrva) || !rrva) return LSFG_MISSING_SHADERS;
    int ok; size_t base = rva_to_off(sec, ns, rrva, &ok); if (!ok) return LSFG_NOT_PE;
    *nres = collect_rcdata(im, sec, ns, base, res, 4096);
    if (*nres < 0) return LSFG_MISSING_SHADERS;
    int v4 = lsfg4_find(res, *nres, shaders);
    if (v4 == LSFG_OK) return LSFG_OK;
    shaders[0] = NULL;
    int nid; const uint32_t *ids = ids_all(&nid);
    for (int i = 0; i < nid; i++) if (!res_shader(res, *nres, ids[i])) return v4;
    return LSFG_OK;
}
static int has_quality(const res_t *res, int nres) {
    for (uint32_t id = QUALITY_FIRST; id <= QUALITY_LAST; id++) if (!res_shader(res, nres, id)) return 0;
    return 1;
}
static int take(lsfg_modules *out, const res_t *hit, uint32_t id) {   // a copy of the module with its bindings renumbered
    uint32_t *w = hit ? malloc(hit->n) : NULL;
    if (!w || out->n >= LSFG_NMODULES_ALL) { free(w); return LSFG_TRANSLATION_FAILED; }
    memcpy(w, hit->p, hit->n);
    renumber(w, hit->n / 4);
    out->m[out->n++] = (lsfg_module){id, (uint32_t)(hit->n / 4), w};
    return LSFG_OK;
}
static int take_shader(lsfg_modules *out, const res_t *hit, uint32_t id) {   // native FP16 SPIR-V, or DXBC translated in memory on load (Lossless Scaling 4)
    if (!hit) return LSFG_MISSING_SHADERS;
    if (is_spirv(hit->p, hit->n)) return take(out, hit, id);
    uint32_t *w = NULL, nw = 0;
    if (lsfg_dxbc_to_spirv(hit->p, hit->n, &w, &nw) || !w || nw < 5 || w[0] != SPIRV_MAGIC || out->n >= LSFG_NMODULES_ALL) {
        free(w);
        return LSFG_TRANSLATION_FAILED;
    }
    renumber(w, nw);   // (set, binding) order, as for the native modules: lsfg_chain.c's layouts
    out->m[out->n++] = (lsfg_module){id, nw, w};
    return LSFG_OK;
}

static int load_optional_quality(lsfg_modules *out, const res_t *res, int nres) {
    int perf_n = out->n;
    for (uint32_t id = QUALITY_FIRST; id <= QUALITY_LAST; id++) {
        if (take_shader(out, res_shader(res, nres, id), id)) {
            for (int i = perf_n; i < out->n; i++) {
                free(out->m[i].words);
                out->m[i] = (lsfg_module){0};
            }
            out->n = perf_n;
            return 0;
        }
    }
    return 1;
}

int lsfg_dll_load(const char *path, lsfg_modules *out) {
    memset(out, 0, sizeof *out);
    uint8_t *b; size_t n; int r = read_file(path, &b, &n);
    if (r) return r;
    img_t im = {b, n};
    static res_t res[4096]; int nres = 0;
    const res_t *shaders[LSFG4_COUNT] = {0};
    r = parse(&im, res, &nres, shaders);
    if (!r && shaders[0]) {
        out->lsfg4 = 1;
        for (int i = 0; i < LSFG4_COUNT && !r; i++)
            r = take_shader(out, shaders[i], LSFG4_FIRST + i);
    } else if (!r) {
        int nid; const uint32_t *ids = ids_all(&nid);
        for (int i = 0; i < nid && !r; i++) r = take_shader(out, res_shader(res, nres, ids[i]), ids[i]);
        if (!r && has_quality(res, nres)) out->quality = load_optional_quality(out, res, nres);
    }
    free(b);
    if (r) lsfg_modules_free(out);
    return r;
}

int lsfg_dll_validate(const char *path) {
    uint8_t *b; size_t n; int r = read_file(path, &b, &n);
    if (r) return r;
    img_t im = {b, n}; static res_t res[4096]; int nres;
    const res_t *shaders[LSFG4_COUNT] = {0};
    r = parse(&im, res, &nres, shaders);
    free(b);
    return r;
}

void lsfg_modules_free(lsfg_modules *m) { for (int i = 0; i < m->n; i++) free(m->m[i].words); memset(m, 0, sizeof *m); }

const lsfg_module *lsfg_module_get(const lsfg_modules *m, uint32_t id) { for (int i = 0; i < m->n; i++) if (m->m[i].id == id) return &m->m[i]; return NULL; }

const char *lsfg_status_name(int s) {
    switch (s) {
    case LSFG_OK: return "ok";
    case LSFG_NOT_INSTALLED: return "no Lossless.dll";
    case LSFG_UNREADABLE: return "Lossless.dll cannot be read";
    case LSFG_NOT_PE: return "not a Windows DLL (PE image)";
    case LSFG_MISSING_SHADERS: return "the DLL lacks the frame generation shaders (another Lossless Scaling version?)";
    case LSFG_TRANSLATION_FAILED: return "shader translation failed";
    case LSFG_UNKNOWN_REVISION: return "unrecognized LSFG 4 shader revision (expected Lossless Scaling 3.3.0.0)";
    default: return "unknown";
    }
}
