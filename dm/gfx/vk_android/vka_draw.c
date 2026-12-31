// Draws and dispatches of the Vulkan replay: nvn_mtl.m's draw path on Vulkan. vka_exec.c walks the records; state records land in the queue's vka_dstate (vka_state_op),
// and each draw resolves its program to shaders (vka_shader.c), opens the dynamic-rendering pass of the bound targets if none is open, takes a pipeline keyed on the state
// Vulkan cannot set dynamically here (vka_pso.c), writes set 0 from the binding records (vka_bind.c's walker: push descriptors when they fit, else a set from the submission
// slot's pool), sets the dynamic state and draws. The pass stays open across draws and closes at anything else (vka_rp_end), followed by a full barrier.
// What is not here yet, each logged once: SINT attachments and integer vertex formats (no variants), DrawTexture, line loops and quads through indirect draws,
// texel buffers, viewport swizzles other than a y flip. Transform feedback from the vertex stage is captured (vka_tf.c); from a geometry
// stage, or of an indirect draw, it is not (logged once)
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_quad_strip.h"
#include "vka_tess.h"
#include "vka_psosync.h"
#include "vka_prim_restart.h"
#include "vka_ndsr_coverage.h"
#include "vka_skipwarn.h"
#include "vka_push.h"
#include "vka_gmem.h"
#include "vka_rt_inputs.h"
#include "vka_color_alias.h"
#include "../nvn/nvn_mtl.h"
#include "../nvn/nvn_dbnd.h"
#include "../../host/plat/plat.h"
#include "vka_gml.h"
#include "game_profile.h"
#include "vka_memu_abi.h"
#include "vka_prepass.h"
#include "vka_wbfollow.h"
#include "vka_rplist.h"
#include "vka_psogate.h"
#include "vka_pushdraw.h"
#include "vka_vdef.h"
#include "vka_dsplanes.h"
#include "vka_rp_area.h"
#include "vka_fgrules.h"
#include <math.h>
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>

static void dy_forget_ds(void);
static VkCommandBuffer g_cb; static unsigned g_slot; static int g_prof, g_dyn_filter = 1, g_pass_keep = 1, g_vb_filter = 1;   // g_prof: this draw is timed (vka_draw)
static int g_prof_all, g_prof_every;   // DM_VK_PROF: every draw timed; the pace line's sample (DM_VK_PACE_PROF): one draw in g_prof_every
static int g_vin_skip = 1;             // DM_VK_VIN_SKIP (vin_build_kept)
static int g_inst_on;   // DM_VK_INSTANCE (the instanced runs below)
static int g_pipe_forget_ds = 1;       // DM_VK_PIPE_FORGET_DS (Qualcomm workaround: re-emit dynamic depth/stencil/vin after pipeline binds)
// The instanced runs' per-instance table is vertex input location INST_LOC at binding INST_BIND (below): valid only on a device whose maxVertexInputAttributes and
// maxVertexInputBindings are above them (Vulkan guarantees 16; Turnip and Qualcomm's driver report 32). Past a limit the driver's behaviour is undefined: DM_VK_INSTANCE
// on a Mali (PanVK) and a PowerVR phone stopped the game with SIGSEGV at the first instanced draw (#59, #228, #321: sig=11 addr=0x40c, the same place in each)
static int inst_device_ok(void) {
    static int v = -1;
    if (v < 0) {
        v = V.props.limits.maxVertexInputAttributes > 30 && V.max_vin_bindings > 31;
        if (!v && VKA_ENV("DM_VK_INSTANCE", 0)) VRED("instanced draws are off: the device allows %u vertex input attributes and %u bindings, the runs need 31 and 32 (DM_VK_INSTANCE)", V.props.limits.maxVertexInputAttributes, V.max_vin_bindings);
    }
    return v;
}
static int g_vattr_clear = 1;   // DM_VK_VATTR_CLEAR: a BindVertexAttribState replaces the whole attribute state, as the Metal backend does (S.nattr = b->n);
                                // 0 = the old merge, where the attributes past its count keep the earlier binds' formats and offsets
uint64_t vka_n_rp;   // render passes the draws opened (vka_exec.c replay statistics)
static uint64_t g_draws, g_skipped, g_dispatches;
static uint64_t g_skip_dev[VKS_N];   // the skips the warning counts by cause (vka_skipwarn.h: the device's, shaders missing from the pack), also counted in g_skipped; read by vka_draw_skips
// The cause of a draw or dispatch skipped for its shaders (resolve's bad): a shader the pack's library does not have (VKA_BAD_MISSING) is the pack's, not the driver's
// What a skipped draw counts for the skipped-work notice (vka_skipwarn.h): a refused shader is the driver's; a shader the pack's library lacks is counted as missing only
// when the run-time layer cannot supply it (DM_VK_LAYER=0 or no layer folder): with the layer on, a missing shader is requested and made while the game runs, so its draws
// are skipped for a while and nobody is told to prepare the game again
int vka_layer_on(void);
#define SKIP_COUNT(bad) do { if (!((bad) & VKA_BAD_MISSING)) g_skip_dev[VKS_SHADER]++; else if (!vka_layer_on()) g_skip_dev[VKS_MISSING]++; } while (0)
static uint32_t g_claim_words;   // the draw's claim words (an upper bound of its primitives): 0 = its geometry shader takes no claim
#define SKIPD(c, ...) do { g_skip_dev[c]++; SKIP(__VA_ARGS__); } while (0)   // (SKIP, counted as a device cause)
#define SKIP(...) do { g_skipped++; static _Atomic int n_; if (atomic_fetch_add(&n_, 1) < 4) VRED(__VA_ARGS__); return; } while (0)

// Whether draws and dispatches run. Without placed guest memory (an emulator's driver) the GPU sees no memory pool, so a game's draws would read nothing and only cost:
// pipeline compiles there take minutes each. Off there by default, on with placed memory; DM_VK_DRAW=0 / 1 overrides, the selftest turns them on for its own memory
static int g_force_draws;
// A game's hook on each draw's vertices (dm/host/android/dbfz_aspect.c sets it): vertex shader key, stream 0's guest address and stride, the index buffer (0: not indexed),
// its type (0 u8, 1 u16, 2 u32; -1 none), base vertex, first vertex of a non-indexed draw, count, and the viewport's size
void (*vka_vertex_hook)(uint64_t vs, uint64_t vb, uint32_t stride, uint64_t ib, int itype, int32_t bv, int32_t first, int32_t count, float vpw, float vph);
// What the hook may ask of the draw instead of rewriting its vertices (memory the game may write again before the GPU reads it): the viewport scaled about a point,
// given as fractions of the viewport from its left and top edges (the draw is squeezed about that point on screen). Reset after each draw
struct vka_vp_adjust { int on; float fx, fy, kx, ky; };   // the same declaration in dm/host/android/dbfz_aspect.c
_Thread_local struct vka_vp_adjust vka_vp_adjust;
void vka_draw_force(int on) { g_force_draws = on; }
static int draws_on(void) {
    int env = VKA_ENV("DM_VK_DRAW", -1); if (env > 0) env = 1;
    int on = g_force_draws || (env >= 0 ? env : (V.placed || V.fd_alias));
    if (!on) VRED_ONCE("draws and dispatches are off (%s): their records are skipped; events, counters and fences still signal", env == 0 ? "DM_VK_DRAW=0" : "no placed guest memory, so the GPU would see no pool; DM_VK_DRAW=1 turns them on");
    return on;
}

// ---------- State ----------
void vka_dstate_reset(vka_dstate *d) {   // NVN's defaults (nvn_mtl.m state_reset)
    memset(d, 0, sizeof *d); d->inited = 1;
    d->patch_size = 3;   // NVN default
    for (int i = 0; i < 8; i++) d->blend[i] = (blend_st){i, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_EQUATION_ADD, NVN_BLEND_EQUATION_ADD};
    d->color = (color_st){0, NVN_LOGIC_OP_COPY, NVN_ALPHA_FUNC_ALWAYS}; d->chmask.mask = 0xffffffffu;
    d->poly = (poly_st){NVN_FACE_NONE, NVN_FRONT_FACE_CCW, NVN_POLYGON_MODE_FILL, 0};
    d->ds = (ds_st){0, 1, NVN_DEPTH_FUNC_LESS, 0, NVN_STENCIL_FUNC_ALWAYS, NVN_STENCIL_FUNC_ALWAYS, 1, 1, 1, 1, 1, 1};
    d->st_vmask[0] = d->st_vmask[1] = d->st_wmask[0] = d->st_wmask[1] = 0xff; d->dr[1] = 1; d->b.samples = 1;
    d->s_vfmt = vka_stamp(); d->s_vbuf = vka_stamp(); d->s_push = vka_stamp();
    for (int st = 0; st < VKA_NSTAGE; st++) { d->s_ssbo[st] = vka_stamp(); d->s_tex[st] = vka_stamp(); }
}
static _Atomic uint64_t g_stamp;
uint64_t vka_stamp(void) { return atomic_fetch_add_explicit(&g_stamp, 1, memory_order_relaxed) + 1; }
int nvn_dpool_base(const void *pool, int tex);   // hle_nvn.c: where a descriptor pool's IDs start in the host table
int vka_state_op(vka_dstate *d, uint32_t op, const void *a, uint32_t size) {
    if (!d->inited) vka_dstate_reset(d);
    if (op != OP_BIND_UBO && op != OP_BIND_UBO_SMALL) { d->bind_gen++; }
    switch (op) {
    case OP_SET_TEX_POOL: case OP_SET_SAMP_POOL: { int tex = op == OP_SET_TEX_POOL, b = nvn_dpool_base(((const p_set_pool *)a)->pool, tex); if (tex) d->b.tex_base = b; else d->b.samp_base = b;
        for (int st = 0; st < VKA_NSTAGE; st++) d->s_tex[st] = vka_stamp();
        break; }
    case OP_BIND_PROGRAM: { const p_bind_program *b = a; int stages = b->stages;
        prog_t recorded;
        int saved = nvn_saved_program(b, size - sizeof(op_hdr), &recorded);
        const prog_t *program = saved ? &recorded : b->prog;
        if (stages & 0x20) d->cprog = b->prog;
        if ((stages & 0x100) && V.ray_query) d->rt.program = b->prog ? b->prog->serial : 0;
        // A graphics program bound with the vertex bit that has another graphics stage but neither a vertex nor a mesh shader leaves the vertex stage as it was, as the hardware does:
        // Little Busters! Converted Edition makes one program per shader and binds each with every graphics bit (BindProgram(vs, 0x1f), then BindProgram(ps, 0x1f)); the pixel bind
        // replaced the vertex stage and every draw lacked a vertex shader (a black screen). A stage the program lacks is still unbound otherwise (Xenoblade Chronicles 2 binds
        // vertex-only programs with 0x1f after vertex + pixel ones; Mario Kart World and Ocarina of Time bind depth-only task / mesh programs with 0xff / 0xc3). A program with a
        // shader the library lacks binds as it says. After upstream nxnative (PR #3055)
        if (b->prog && (stages & 1)) { unsigned m = vka_prog_stage_mask(program); if ((m & 0x1e) && !(m & (0x81u | VKA_STAGE_UNKNOWN))) stages &= ~1; }
        d->saved_mask &= ~(unsigned)stages;
        for (int st = 0; st < VKA_NSTAGE; st++) if (stages >> st & 1) {
            if (st != 5) d->bst[st] = b->prog;
            if (saved) {
                d->saved_mask |= 1u << st;
                prog_t *dst = &d->saved_program[st];
                if (dst->serial != recorded.serial || dst->magic != NVN_SAVED_PROGRAM) {
                    dst->magic = recorded.magic; dst->serial = recorded.serial; dst->nstage = recorded.nstage;
                    memcpy(dst->sd, recorded.sd, recorded.nstage * sizeof *dst->sd);
                }
            }
        }   // NVN binds per stage (nvn_mtl.m bind_stages); 6 / 7: NVN2's task and mesh
        break; }
    case OP_BIND_STATE: {
        const p_bind_state *b = a; blend_st bs;
        switch (b->kind) {
        case 0: memcpy(&bs, b->bytes, sizeof bs); d->blend[bs.target] = bs; break;
        case 1: memcpy(&d->color, b->bytes, sizeof d->color); break;
        case 2: memcpy(&d->chmask, b->bytes, sizeof d->chmask); break;
        case 3: memcpy(&d->ms, b->bytes, sizeof d->ms); break;
        case 4: memcpy(&d->poly, b->bytes, sizeof d->poly); break;
        case 5: memcpy(&d->ds, b->bytes, sizeof d->ds); break;
        }
        break; }
    case OP_BIND_VATTR: { const p_bind_vattr *b = a; d->s_vfmt = vka_stamp();
        // The bind replaces the attribute state, as the Metal backend does (S.nattr = b->n): shader inputs past its count read NVN's default attribute (vin_build).
        // Merging kept the attributes past the count from earlier binds, so such an input read another mesh's format and offset from this mesh's stream.
        if (b->first >= 0 && b->first + b->n <= 32) {   // NVN2: 32 attributes
            if (g_vattr_clear) { memset(d->attr, 0, sizeof d->attr); d->nattr = 0; }
            memcpy(&d->attr[b->first], b->st, 4 * (size_t)b->n); if (b->first + b->n > d->nattr) d->nattr = b->first + b->n;
        }
        break; }
    case OP_BIND_VSTREAM: { const p_bind_vstream *b = a; d->s_vfmt = vka_stamp(); if (b->first >= 0 && b->first + b->n <= 16) { memcpy(&d->stream[b->first], b->st, 8 * (size_t)b->n); if (b->first + b->n > d->nstream) d->nstream = b->first + b->n; } break; }
    case OP_BIND_VBUF: case OP_BIND_VBUF1: { p_bind_vbuf tmp; const p_bind_vbuf *b = vbuf_rec(op, a, &tmp); d->s_vbuf = vka_stamp(); if (b->first >= 0 && b->first + b->n <= 16) memcpy(&d->vbuf[b->first], b->r, sizeof *b->r * (size_t)b->n); break; }
    case OP_BIND_UBO: case OP_BIND_UBO_SMALL: { p_bind_buf tmp; const p_bind_buf *b = bind_buf_rec(op, a, &tmp); if (b->stage == 8 && (unsigned)b->index < 16) { d->rt.uniform[b->index][0] = b->addr; d->rt.uniform[b->index][1] = b->size; break; }
        if (b->stage >= 0 && b->stage < VKA_NSTAGE && b->index >= 0 && b->index < 16) { d->ubo_dirty[b->stage] |= 1u << b->index; d->b.ubo[b->stage][b->index] = (vka_range){b->addr, b->size}; } break; }
    case OP_BIND_SSBO: { const p_bind_buf *b = a;
        if (b->stage == 8 && (unsigned)b->index < 16) { d->rt.storage[b->index][0] = b->addr; d->rt.storage[b->index][1] = b->size; break; }
        if (b->stage >= 0 && b->stage < VKA_NSTAGE && b->index >= 0 && b->index < 16) { d->b.ssbo[b->stage][b->index] = (vka_range){b->addr, b->size}; d->s_ssbo[b->stage] = vka_stamp(); } break; }
    case OP_BIND_TEX: case OP_BIND_TEX1: { p_bind_handles t1; const p_bind_handles *b = bind_rec(op, a, &t1);
        if (b->n < 0 || b->n > 32) { VRED_ONCE("texture bind record with count %d: overwritten after recording", b->n); break; }
        uint64_t h[32]; memcpy(h, b->h, 8 * (size_t)b->n);
        if (b->defer && b->src && b->n) {   // BindTexturesDeferred: the handles as memory holds them now (nvn_mtl.m bh_fresh); placed guest memory read directly, else through the fault-safe read
            // src is the game's NVNtextureHandle array (8 bytes a handle, as bh_fresh and the capture read it), of which the GPU takes the low 32 bits (hle_nvn.c bind_handles_chunk).
            // This read used to take 4-byte words, so in a record of more than one handle, handle k was a half of handle k / 2 (a bind of more than 32 handles is split into such records)
            uint64_t w[32];
            if (vka_addr(b->src, 8u * (uint64_t)b->n, NULL, NULL, NULL)) { memcpy(w, (const void *)(uintptr_t)b->src, 8 * (size_t)b->n); for (int k = 0; k < b->n; k++) h[k] = (uint32_t)w[k]; }
            else if (!plat_mem_read(b->src, w, 8 * (size_t)b->n)) for (int k = 0; k < b->n; k++) h[k] = (uint32_t)w[k];   // one read for the run (they are in the game's heap; profile p2: 3.4 % in process_vm_readv)
            else for (int k = 0; k < b->n; k++) { uint32_t lo; if (!plat_mem_read(b->src + 8u * k, &lo, 4)) h[k] = lo; }   // a run across an unreadable page: handle by handle (its low half)
        }
        if (b->stage == 8 && (unsigned)b->first <= 256u - b->n) memcpy(d->rt.tex + b->first, h, 8u * b->n);
        if (b->stage >= 0 && b->stage < VKA_NSTAGE && b->first >= 0 && b->first + b->n <= VKA_NTEX) { memcpy(&d->b.tex[b->stage][b->first], h, 8 * (size_t)b->n); d->s_tex[b->stage] = vka_stamp(); }
        break; }
    case OP_BIND_SAMP: { const p_bind_handles *b = a;
        if (b->stage == 8 && (unsigned)b->n <= 32 && (unsigned)b->first < 128) {
            unsigned count = b->n < 128 - b->first ? b->n : 128 - b->first;
            memcpy(d->rt.samp + b->first, b->h, 8u * count); break;
        }
        if (b->stage >= 0 && b->stage < VKA_NSTAGE && b->first >= 0 && b->n >= 0 && b->first + b->n <= 128) { memcpy(&d->b.samp[b->stage][b->first], b->h, 8 * (size_t)b->n); d->s_tex[b->stage] = vka_stamp(); } break; }
    case OP_BIND_IMG: { const p_bind_handles *b = a;
        if (b->stage == 8 && (unsigned)b->n <= 32 && (unsigned)b->first < 8) {
            unsigned count = b->n < 8 - b->first ? b->n : 8 - b->first;
            memcpy(d->rt.img + b->first, b->h, 8u * count); break;
        }
        if (b->stage >= 0 && b->stage < VKA_NSTAGE && b->first >= 0 && b->n >= 0 && b->first + b->n <= 32) { memcpy(&d->b.img[b->stage][b->first], b->h, 8 * (size_t)b->n); d->s_tex[b->stage] = vka_stamp(); } break; }
    case OP_STENCIL: { const p_stencil *b = a;
        for (int f = 0; f < 2; f++) if (b->face & (1 << f)) { if (b->which == 0) d->st_vmask[f] = (uint32_t)b->value_mask; else if (b->which == 1) d->st_wmask[f] = (uint32_t)b->mask; else d->st_ref[f] = (uint32_t)b->ref; }
        break; }
    case OP_POLY_OFFSET: d->po = *(const p_poly_offset *)a; break;
    case OP_VIEWPORTS: if (nvn_apply_viewports(d->vp, d->vp_origin, a)) d->has_vp = 1; break;
    case OP_DEPTH_RANGE: { const p_depth_range *b = a; d->dr[0] = b->n; d->dr[1] = b->f; break; }
    case OP_DEPTH_CLAMP: d->depth_clamp = ((const p_depth_clamp *)a)->on; break;
    case OP_DEPTH_BOUNDS: d->dbnd = *(const p_depth_bounds *)a; break;
    case OP_VP_SWIZZLE: nvn_apply_vp_swizzles(d->vp_sw, a); break;
    case OP_BLEND_COLOR: memcpy(d->blend_color, ((const p_blend_color *)a)->rgba, 16); break;
    case OP_ALPHA_REF: d->alpha_ref = ((const p_alpha_ref *)a)->ref; break;
    case OP_PUSH_CONST: { const p_push_const *b = a; if ((uint32_t)b->offset + b->size <= DMSH_PUSH_SIZE) { memcpy(d->b.push[b->compute ? 1 : 0] + b->offset, b->data, b->size); d->s_push = vka_stamp(); } break; }
    case OP_TF_BIND: { const p_tf_bind *b = a; if (b->index >= 0 && b->index < 4) d->tf[b->index] = *b; break; }   // kept for the captures (vka_tf.c)
    case OP_TF_STATE: { const p_tf_state *b = a; d->tf_on = b->what == 0 || b->what == 3; break; }
    case OP_PRIM_RESTART: d->restart = *(const p_prim_restart *)a; break;
    case OP_PATCH_SIZE: d->patch_size = ((const p_patch_size *)a)->size; break;
    case OP_RAST_DISCARD: d->rast_discard = ((const p_rast_discard *)a)->on; break;
    default: return 0;
    }
    return 1;
}

// ---------- Static buffers: zeros, a write sink, the support buffer, absent vertex inputs' defaults ----------
static vka_span g_zero, g_sink, g_support, g_vdef;   // g_vdef: vka_vdef.h (vin_build); g_zero stays all zero for the unbound descriptors and streams
static int g_replay_variant = VKAP_COMBINED;
static int statics(void) {
    static int ok = -1; if (ok >= 0) return ok;
    int variant = VKA_ENV("DM_VK_REPLAY_VARIANT", VKAP_COMBINED);
    if (variant >= VKAP_BASELINE && variant <= VKAP_COMBINED) g_replay_variant = variant;
    VLOG("replay variant=%d compute_cache=%d inplace_push=%d", g_replay_variant,
         g_replay_variant != VKAP_BASELINE, g_replay_variant == VKAP_COMBINED);
    ok = vka_static(65536, V.ub_align > V.sb_align ? V.ub_align : V.sb_align, &g_zero) && vka_static(65536, V.sb_align, &g_sink) && vka_static(VKA_SUPPORT_SIZE, V.ub_align, &g_support) && vka_static(VKA_VDEF_SIZE, 16, &g_vdef);
    if (ok) { memset(g_zero.ptr, 0, 65536); memset(g_sink.ptr, 0, 65536); vka_support_fill(g_support.ptr, VKA_SUPPORT_SIZE); vka_vdef_fill(g_vdef.ptr); }
    return ok;
}

// ---------- Descriptor sets that do not fit a push (per submission slot) ----------
enum { MAXPOOLS = 64 };   // (a slot's pools are made at its first set that does not fit a push)
static VkDescriptorPool g_dp[VKA_NSLOT][MAXPOOLS]; static int g_ndp[VKA_NSLOT], g_cur_dp[VKA_NSLOT];
void vka_dyn_invalidate(void);
static void drv_memo_reset(void);
static void rp_miss_reset(void);   // g_miss, below: a submission's draws start the render-area miss counts again
void vka_draw_sub_begin(VkCommandBuffer cb, unsigned slot) {
    g_cb = cb; g_slot = slot % VKA_NSLOT; vka_dyn_invalidate();
    rp_miss_reset();
    { void vka_mem_rec_thread(void); vka_mem_rec_thread(); }   // the address lookups' cache outside TLS for the recording thread (vka_mem.c)
    drv_memo_reset();   // the last submission's scratch spans go with its fence
    g_prof_all = VKA_ENV("DM_VK_PROF", 0) != 0; g_prof = g_prof_all; g_prof_every = VKA_ENV("DM_VK_PACE_LOG", 5000) > 0 ? VKA_ENV("DM_VK_PACE_PROF", 16) : 0; g_dyn_filter = VKA_ENV("DM_VK_DYN_FILTER", !V.qcom_old); g_pass_keep = VKA_ENV("DM_VK_PASS_KEEP", 1); g_vb_filter = VKA_ENV("DM_VK_VB_FILTER", 1); g_inst_on = VKA_ENV("DM_VK_INSTANCE", 0) && inst_device_ok();   // live: from this submission
    g_vin_skip = VKA_ENV("DM_VK_VIN_SKIP", 1);
    g_vattr_clear = VKA_ENV("DM_VK_VATTR_CLEAR", 1);
    g_pipe_forget_ds = VKA_ENV("DM_VK_PIPE_FORGET_DS", V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY) != 0;
    for (int i = 0; i < g_ndp[g_slot]; i++) vk.vkResetDescriptorPool(V.dev, g_dp[g_slot][i], 0);   // the slot's last submission is done (mtl_sub_begin waited for it)
    if (vka_cb_reset_flags() && g_ndp[g_slot] > 1 && vk.vkDestroyDescriptorPool) {   // DM_VK_CB_RELEASE (vka.h): the pools a large submission added go back to the driver
        for (int i = 1; i < g_ndp[g_slot]; i++) vk.vkDestroyDescriptorPool(V.dev, g_dp[g_slot][i], NULL);
        g_ndp[g_slot] = 1;
    }
    g_cur_dp[g_slot] = 0;
    vka_pso_trim();
    vka_pso_save(0);
    static int ph; VkImageView placeholder(uint8_t dim, int storage);
    if (!ph && statics()) {   // the placeholders are made here, outside any pass (their first use records a clear): for a device without null descriptors, and for sets (set_no_nulls)
        ph = 1; static const uint8_t dims[] = {1, 2, 3, 1 | DMSH_VK_DIM_ARRAY, 3 | DMSH_VK_DIM_ARRAY};
        for (size_t i = 0; i < sizeof dims; i++) for (int c = 0; c < 3; c++) placeholder(dims[i] | (c == 1 ? DMSH_VK_DIM_SINT : c == 2 ? DMSH_VK_DIM_UINT : 0), 0);
    }
}
void vka_draw_slot_release(unsigned slot) {
    if (slot >= VKA_NSLOT) return;
    for (int i = 0; i < g_ndp[slot]; i++) { if (g_dp[slot][i] && vk.vkDestroyDescriptorPool) vk.vkDestroyDescriptorPool(V.dev, g_dp[slot][i], NULL); g_dp[slot][i] = VK_NULL_HANDLE; }
    g_ndp[slot] = g_cur_dp[slot] = 0;
}
int vka_push_draw_for(uint32_t ndesc) {
    char b[16];
    int set = vka_env_str("DM_VK_PUSH_DRAW", b, sizeof b);
    int env = set ? (VKA_ENV("DM_VK_PUSH_DRAW", 0) != 0) : -1;
    return vkpd_use_push(V.push_desc && vk.vkCmdPushDescriptorSetKHR != NULL,
                         V.max_push, ndesc, V.qcom_old, env);
}
VkDescriptorSet vka_draw_set_alloc(VkDescriptorSetLayout l) {
    for (;;) {
        int i = g_cur_dp[g_slot];
        if (i == g_ndp[g_slot]) {
            if (i == MAXPOOLS) { VRED_ONCE("descriptor pools exhausted in one submission"); return VK_NULL_HANDLE; }
            VkDescriptorPoolSize ps[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8192}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2048}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8192},
                                         {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1024}, {VK_DESCRIPTOR_TYPE_SAMPLER, 1024}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024},
                                         {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 256}, {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 256}};
            VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1024, .poolSizeCount = sizeof ps / sizeof *ps, .pPoolSizes = ps};
            if (vk.vkCreateDescriptorPool(V.dev, &pi, NULL, &g_dp[g_slot][i])) { VRED_ONCE("descriptor pool not made"); return VK_NULL_HANDLE; }
            g_ndp[g_slot]++;
        }
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_dp[g_slot][i], .descriptorSetCount = 1, .pSetLayouts = &l};
        VkDescriptorSet s; VkResult r = vk.vkAllocateDescriptorSets(V.dev, &ai, &s);
        if (!r) return s;
        if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) { VRED_ONCE("vkAllocateDescriptorSets %d", r); return VK_NULL_HANDLE; }
        g_cur_dp[g_slot]++;
    }
}

// ---------- The render pass ----------
// Render targets by value (rt_same): each attachment's texture serial (0: none; a texture never initialized has no image, vka_tex_get) and view. Each SET_RT record holds
// a fresh tex_t snapshot (hle_nvn.c nvnCommandBufferSetRenderTargets), so the same targets bound again come in other pointers: comparing pointers ended the pass (and did
// the waiting clears outside it) at every repeated SET_RT (ELDEN RING's parallel command buffers each bind the G-buffer again; Splatoon Raiders' ink map occlusion queries)
typedef struct { uint64_t id; uint8_t has_v; view_t v; } rt_att;
typedef struct { uint8_t n; int has; rt_att c[8], d; } rt_key;
static struct {
    vka_fit_map fit;   // Spatial output coordinates, only for draws into this window after the spatial pass
    int on, classic; VkRect2D area; uint32_t full_w, full_h, layers, samples; int area_cut;   // classic: begun as a VkRenderPass (DM_VK_CLASSIC_RP); area_cut: the DM_VK_RP_AREA mode that narrowed the area (rp_area_fits checks by it)
    int depth_color;   // slot zero is private to the depth-only driver workaround
    int mask_color;    // the same for a pass without colour targets whose pixel shaders discard
    int fragdepth;     // the depth image has been written by such a pass (vka_img)
    uint8_t omitted;   // colour slots left empty until a later draw needs them
    uint32_t ncolor; VkFormat cf[8]; uint8_t ckind[8]; VkFormat df, sf;
    vka_img *cim[8]; uint32_t clv[8], cl0[8]; int nci;   // the colour attachments (DM_VK_NANSCAN)
    VkFormat cwf[8]; uint64_t cts[8];                     // each one's format as the pass writes it (its view's) and its texture's serial (vka_rp_att_fmt)
    rt_key rt;                                           // the targets it was opened for (rt_same): a later SET_RT of the same targets keeps it open
    uint32_t cnl[8], dnl; VkExtent2D cext[8], dext;      // each attachment's layers and level size (clears in the pass must cover what they would outside it)
    int swrite;                                          // a draw of the pass wrote memory (storage buffers or images, raw global stores, a geometry shader's claim)
    int bar_pending;                                     // a game barrier came inside the pass and was taken there (vka_rp_game_barrier): the draws after it are checked (bar_hazard)
    int rt_cont, dread;                                  // SET_RT continued the pass; the planes of its depth / stencil attachment draws of the pass sampled (vka_dsplanes.h)
    int zwrote, swrote;                                  // a clear or draw of the pass wrote depth; one wrote stencil (an operation that changes it: vkds_stencil_writes)
    struct { vka_img *im, *sh; uint32_t lv, l0, nl, bw, bh; vka_span tail; } bc[8]; int nbc;   // block-compressed targets drawn through their shadows (bcrt_attach), copied back at the pass end
} R;
// Inline uniform updates (OP_UPDATE_UB) that came with a render pass open (DM_VK_UB_DEFER, default 1): Vulkan forbids vkCmdCopyBuffer inside a rendering pass, and ending the
// pass for each update split Splatoon Raiders' 6400x6400 ink-map occlusion-query pass 150-1,550 times a frame (7 inline updates per query). While R.on is open, the updates are
// recorded in g_gw at once (vka_tex_gw_update) and coalesced here: draws in the pass whose uniform buffers overlap UB bind a scratch shadow reconstructed by vka_tex_gw_read, a
// draw whose non-UBO buffers overlap UB (or whose UBO has an uncompleted opaque GPU write) ends the pass first (ub_hazard), and vka_rp_end flushes UB to placed guest RAM
enum { UB_MAX = 256 };
static struct {
    int n, m_valid; uint64_t lo, hi, seq, m_seq, m_addr, m_size; vka_span m_span;
    struct { uint64_t dst, n, cap; uint8_t *data; } e[UB_MAX];
} UB;
static int ub_overlaps(uint64_t addr, uint64_t size) {
    uint64_t b = addr + size;
    if (!UB.n || !size || b <= UB.lo || addr >= UB.hi) return 0;
    for (int i = 0; i < UB.n; i++) if (UB.e[i].dst < b && addr < UB.e[i].dst + UB.e[i].n) return 1;
    return 0;
}
static void ub_apply(uint64_t addr, void *out, size_t size) {
    uint64_t b = addr + size;
    if (!UB.n || !size || b <= UB.lo || addr >= UB.hi) return;
    uint8_t *c = out;
    for (int i = 0; i < UB.n; i++) {
        uint64_t lo = UB.e[i].dst > addr ? UB.e[i].dst : addr, hi = UB.e[i].dst + UB.e[i].n < b ? UB.e[i].dst + UB.e[i].n : b;
        if (lo < hi) memcpy(c + (lo - addr), UB.e[i].data + (lo - UB.e[i].dst), (size_t)(hi - lo));
    }
}
static void ub_flush(void) {
    if (!UB.n) return;
    int n = UB.n; UB.n = 0; UB.m_valid = 0;
    uint64_t last_d = 0, last_n = 0;
    // Finish earlier reads and writes before overwriting placed buffer data.
    vka_barrier_stages(g_cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    vka_rw_pre(g_cb);
    for (int i = 0; i < n; i++) {
        uint64_t dst = UB.e[i].dst, sz = UB.e[i].n; const uint8_t *data = UB.e[i].data;
        for (int j = 0; j < i; j++) if (UB.e[j].dst < dst + sz && dst < UB.e[j].dst + UB.e[j].n) {
            vka_barrier_stages(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
            break;
        }
        vka_span s; if (!sz || !vka_scratch(sz, 16, &s)) { VRED_ONCE("inline uniform update at %#llx (%llu bytes): no staging memory, the update is lost", (unsigned long long)dst, (unsigned long long)sz); continue; }
        memcpy(s.ptr, data, (size_t)sz);
        for (uint64_t done = 0; done < sz;) {
            VkBuffer b; VkDeviceSize o; uint64_t k = vka_addr_run_need(dst + done, sz - done, &b, &o, "an inline uniform update");
            if (!k) { VRED_ONCE("inline buffer update at %#llx is not in placed guest RAM", (unsigned long long)(dst + done)); break; }
            VkBufferCopy c = {s.off + done, o, k}; vk.vkCmdCopyBuffer(g_cb, s.buf, b, 1, &c); done += k;
        }
        last_d = dst; last_n = sz;
    }
    vka_barrier_stages(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    if (last_n) vka_rw_point(g_cb, 'u', 0, last_n, last_d);
}
void vka_ub_flush(void) {
    if (!R.on && UB.n) {
        vka_disp_settle(g_cb);
        ub_flush();
    }
}
static void inst_close(void);
static void pc_flush(void);
int vka_rp_ub_defer(uint64_t dst, uint64_t n, const void *data) {
    if (!g_cb || !n || n > 65536 || !VKA_ENV("DM_VK_UB_DEFER", 1)) return 0;
    if (!R.on && !VKA_ENV("DM_VK_UB_DEFER_OUTSIDE", 1)) return 0;
    if (!R.on) pc_flush();   // An earlier deferred attachment clear must run before recording these writes.
    for (uint64_t done = 0; done < n;) {
        VkBuffer b; VkDeviceSize o; uint64_t k = vka_addr_run(dst + done, n - done, &b, &o);
        if (!k) return 0;
        done += k;
    }
    int slot = -1;
    for (int i = UB.n - 1; i >= 0; i--) {
        uint64_t lo = UB.e[i].dst, hi = lo + UB.e[i].n;
        if (lo <= dst && dst + n <= hi) { slot = i; break; }
        if (i == UB.n - 1 && hi == dst) { slot = i; break; }
        if (lo < dst + n && dst < hi) break;
    }
    if (slot >= 0) {
        uint64_t need = (dst - UB.e[slot].dst) + n;
        if (need > UB.e[slot].cap) {
            uint64_t nc = need < 256 ? 256 : need * 2; uint8_t *p = realloc(UB.e[slot].data, (size_t)nc);
            if (!p) return 0;
            UB.e[slot].data = p; UB.e[slot].cap = nc;
        }
        memcpy(UB.e[slot].data + (dst - UB.e[slot].dst), data, (size_t)n);
        if (need > UB.e[slot].n) UB.e[slot].n = need;
    } else {
        if (UB.n == UB_MAX) return 0;
        int i = UB.n;
        if (n > UB.e[i].cap) {
            uint64_t nc = n < 256 ? 256 : n * 2; uint8_t *p = realloc(UB.e[i].data, (size_t)nc);
            if (!p) return 0;
            UB.e[i].data = p; UB.e[i].cap = nc;
        }
        memcpy(UB.e[i].data, data, (size_t)n);
        UB.e[i].dst = dst; UB.e[i].n = n;
        if (!UB.n || dst < UB.lo) UB.lo = dst;
        UB.n++;
    }
    if (dst + n > UB.hi) UB.hi = dst + n;
    UB.seq++; UB.m_valid = 0;
    vka_tex_gw_update(dst, n, data);
    { void inst_reset_on_ub(void); inst_reset_on_ub(); }
    return 1;
}
// Clears waiting for the pass of their targets (vka_rp_clear), in order: the next draw over the same targets opens its pass with them (loadOp CLEAR, or vkCmdClearAttachments),
// anything else does them outside a pass first (pc_flush), as before
enum { NPC = 16 };
static struct { int n, rt_cont; rt_key rt; vka_pclear c[NPC]; } PC;   // rt_cont: a SET_RT of the same targets came while they waited (the pass opening with them takes it)
static void pc_flush(void) { int n = PC.n; PC.n = 0; PC.rt_cont = 0; for (int i = 0; i < n; i++) vka_clear_outside(&PC.c[i]); }
// The same targets: the same textures and the same views of them (field by field: the records' padding is not compared)
static int view_same(const view_t *a, const view_t *b) {
    return a->set_levels == b->set_levels && a->set_layers == b->set_layers && a->set_format == b->set_format && (!a->set_levels || (a->base_level == b->base_level && a->nlevels == b->nlevels)) &&
           (!a->set_layers || (a->min_layer == b->min_layer && a->nlayers == b->nlayers)) && (!a->set_format || a->format == b->format);
}
static rt_att rt_att_of(const tex_t *t, const view_t *v, int has_v) {
    rt_att a = {t ? t->serial : 0, 0, {0}};
    if (a.id && has_v) { a.has_v = 1; a.v = *v; }
    return a;
}
static rt_key rt_key_of(const p_set_rt *rt, int has_rt) {
    rt_key k; memset(&k, 0, sizeof k);
    if (!(k.has = has_rt)) return k;
    k.n = (uint8_t)(rt->n < 0 ? 0 : rt->n > 8 ? 8 : rt->n); k.d = rt_att_of(rt->depth, &rt->dview, rt->has_dview);
    for (int i = 0; i < k.n; i++) k.c[i] = rt_att_of(rt->color[i], &rt->cview[i], rt->has_cview[i]);
    return k;
}
static int att_same(const rt_att *a, const rt_att *b) { return a->id == b->id && a->has_v == b->has_v && (!a->has_v || view_same(&a->v, &b->v)); }
static int rt_key_same(const rt_key *a, const rt_key *b) {
    if (a->has != b->has || a->n != b->n || !att_same(&a->d, &b->d)) return 0;
    for (int i = 0; i < a->n; i++) if (!att_same(&a->c[i], &b->c[i])) return 0;
    return 1;
}
static int rt_same(const p_set_rt *rt, int has_rt, const rt_key *k) { rt_key a = rt_key_of(rt, has_rt); return rt_key_same(&a, k); }
// ---------- Classic render passes (DM_VK_CLASSIC_RP) ----------
// The game's passes as VkRenderPass objects begun with an imageless VkFramebuffer instead of dynamic rendering. Qualcomm's driver (Adreno 740, 512.863) spends 13 us of
// CPU in a vkCmdBeginRendering + vkCmdEndRendering pair at the least and ~40 us in Donkey Kong Bananza's level (a quarter of the encoder thread, with ~110 passes a frame);
// a render pass with an imageless framebuffer takes ~1.5 us (a Vulkan micro-benchmark on the same device). Render passes and framebuffers are made once per shape and kept (by targets' formats,
// loads and clears; by each attachment's image flags, usage, size and view formats); every attachment stays in GENERAL as before. Pipelines are made against a render
// pass of the same formats (vka_rp_compat: Vulkan's compatibility ignores loads and clears); graphics pipeline libraries take the same render pass (vka_pso.c gpl_link). Restart only
int vka_classic_rp(void) {   // decided once, after the device is made (V.imageless): pipelines and passes must agree for the whole run
    static int on = -1;
    if (on < 0 && V.dev) { const char *e = getenv("DM_VK_CLASSIC_RP"); int want = e && atoi(e) != 0; on = want && V.imageless;
        if (on) VLOG("classic render passes (DM_VK_CLASSIC_RP)"); else if (want) VRED("classic render passes (DM_VK_CLASSIC_RP) need imagelessFramebuffer, which this device lacks: dynamic rendering"); }
    return on > 0;
}
typedef struct { VkFormat cf[8]; uint32_t n; VkFormat ds; uint32_t d, s, samples, clear; } rpkey;   // clear: bit i colour i, bit 8 depth, bit 9 stencil
_Static_assert(sizeof(rpkey) <= VKRL_KEYMAX, "rpkey fits the render pass list's key");
// Every shape's render pass is kept for the run (the pipelines made against it hold no reference, but each pass begun with it does until its fence): the list grows, so a
// shape past any cap never makes a new VkRenderPass per pass (the 256-entry array this was did, and leaked one at each). Passes and pipelines take separate objects of
// the same shape (vka_rplist.h: use VKRL_PASS or VKRL_PIPE), so a render pass the driver was given in a pipeline create it refused is never begun; DM_VK_RP_SHARED=1
// (read once) gives pipelines the passes' objects, as before 2026-11-21 (the A/B for Qualcomm's crash in vkCmdBeginRenderPass after refused pipelines)
static vkrl g_rpl; static pthread_mutex_t g_rpmu = PTHREAD_MUTEX_INITIALIZER;
static VkRenderPass rp_obtain(const rpkey *k, int use) {
    pthread_mutex_lock(&g_rpmu);
    VkRenderPass have = (VkRenderPass)vkrl_find(&g_rpl, use, k, sizeof *k);
    if (have) { pthread_mutex_unlock(&g_rpmu); return have; }
    VkAttachmentDescription at[9]; VkAttachmentReference cr[8], dr; uint32_t na = 0;
    VkSampleCountFlagBits sc = (VkSampleCountFlagBits)(k->samples ? k->samples : 1);
    for (uint32_t i = 0; i < k->n; i++) {
        if (k->cf[i] == VK_FORMAT_UNDEFINED) { cr[i] = (VkAttachmentReference){VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL}; continue; }
        at[na] = (VkAttachmentDescription){0, k->cf[i], sc, k->clear >> i & 1 ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE,
                                           VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL};
        cr[i] = (VkAttachmentReference){na++, VK_IMAGE_LAYOUT_GENERAL};
    }
    if (k->ds) {
        at[na] = (VkAttachmentDescription){0, k->ds, sc, k->d && (k->clear >> 8 & 1) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE,
                                           k->s && (k->clear >> 9 & 1) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL};
        dr = (VkAttachmentReference){na++, VK_IMAGE_LAYOUT_GENERAL};
    }
    VkSubpassDescription sd = {0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, k->n, cr, NULL, k->ds ? &dr : NULL, 0, NULL};
    VkRenderPassCreateInfo ci = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = na, .pAttachments = at, .subpassCount = 1, .pSubpasses = &sd};
    VkRenderPass r = VK_NULL_HANDLE; VkResult e = vk.vkCreateRenderPass(V.dev, &ci, NULL, &r);
    if (e) { VRED_ONCE("vkCreateRenderPass %d", e); r = VK_NULL_HANDLE; }
    else {
        if (!vkrl_add(&g_rpl, use, k, sizeof *k, (uint64_t)r)) VRED_ONCE("render pass list: out of memory");
        if ((g_rpl.n & (g_rpl.n - 1)) == 0 && g_rpl.n >= 256) VLOG("classic render passes: %d shapes", g_rpl.n);
    }
    pthread_mutex_unlock(&g_rpmu);
    return r;
}
VkRenderPass vka_rp_compat(const VkFormat *cf, uint32_t n, VkFormat df, VkFormat sf, uint32_t samples) {
    static int shared = -1; if (shared < 0) shared = VKA_ENV("DM_VK_RP_SHARED", 0) != 0;
    rpkey k; memset(&k, 0, sizeof k);
    if (n > 8) n = 8; memcpy(k.cf, cf, n * sizeof *cf); k.n = n; k.ds = df ? df : sf; k.d = df != 0; k.s = sf != 0; k.samples = samples ? samples : 1;
    return rp_obtain(&k, shared ? VKRL_PASS : VKRL_PIPE);
}
// The driver refused a whole graphics pipeline made against rp (vka_pso.c full_pipeline): rp is retired for later pipelines of its shape (vka_rplist.h). One line per
// render pass, the first 16
void vka_rp_refused(VkRenderPass rp, VkResult r) {
    if (!rp) return;
    pthread_mutex_lock(&g_rpmu);
    int first = vkrl_refused(&g_rpl, (uint64_t)rp); vkrl_ent *x = vkrl_of(&g_rpl, (uint64_t)rp); int pipe = x && x->use == VKRL_PIPE; uint32_t nref = g_rpl.refused, nret = g_rpl.retired;
    pthread_mutex_unlock(&g_rpmu);
    static _Atomic int n;
    if (first && atomic_fetch_add(&n, 1) < 16)
        VLOG("classic render passes: a pipeline made against render pass %#llx was refused (%d): %s (%u refusals, %u render passes retired so far)", (unsigned long long)(uint64_t)rp, r,
             pipe ? "that render pass is no longer given to pipelines (passes never begin it)" : "passes begin that render pass (DM_VK_RP_SHARED=1)", nref, nret);
}
// For the crash report (vka_enc.c crash_note, in the signal handler: no lock, read only): what the list knows of a render pass the encoder was beginning
void vka_rp_crash_note(uint64_t rp) {
    const vkrl_ent *x = NULL;
    for (int i = 0; i < g_rpl.n; i++) if (g_rpl.e[i].rp == rp) { x = &g_rpl.e[i]; break; }
    if (!x) { fprintf(stderr, "[dm] fault render pass: %#llx is not in the classic render pass list (%d)\n", (unsigned long long)rp, g_rpl.n); return; }
    const rpkey *k = (const rpkey *)x->key;
    fprintf(stderr, "[dm] fault render pass: %#llx, %s object, %u colour (%d %d %d %d), depth/stencil %d, samples %u, clears %#x; pipelines refused against it %u; in the run %u refused, %u retired\n",
            (unsigned long long)rp, x->use == VKRL_PIPE ? "pipeline" : "pass", k->n, k->cf[0], k->cf[1], k->cf[2], k->cf[3], k->ds, k->samples, k->clear, x->refused, g_rpl.refused, g_rpl.retired);
}
typedef struct { VkImageCreateFlags fl; VkImageUsageFlags u; uint32_t w, h, nl, nvf; VkFormat vf[6]; } fbatt;
typedef struct { VkRenderPass rp; uint32_t w, h, layers, na; fbatt a[9]; } fbkey;
// Imageless framebuffers by shape, kept for the run (they name no image, so an image's end does not end them). An open-addressed table that doubles at half full: with
// classic passes on, every pipeline is made against a VkRenderPass, so a pass that fell back to dynamic rendering for want of a framebuffer would draw with pipelines
// it is not compatible with
typedef struct { fbkey k; VkFramebuffer fb; uint64_t h; int used; } fbent;
static fbent *g_fbc; static uint32_t g_fbcap, g_fbn;
static uint64_t fb_hash(const fbkey *k) { uint64_t h = 1469598103934665603ull; const uint8_t *p = (const uint8_t *)k; for (size_t i = 0; i < sizeof *k; i++) { h ^= p[i]; h *= 1099511628211ull; } return h; }
static int fb_grow(void) {
    uint32_t nc = g_fbcap ? 2 * g_fbcap : 1024; fbent *n = calloc(nc, sizeof *n);
    if (!n) return 0;
    for (uint32_t i = 0; i < g_fbcap; i++) if (g_fbc[i].used) { uint32_t j = (uint32_t)g_fbc[i].h & (nc - 1); while (n[j].used) j = (j + 1) & (nc - 1); n[j] = g_fbc[i]; }
    free(g_fbc); g_fbc = n; g_fbcap = nc;
    if (nc > 1024) VLOG("classic render passes: framebuffer table %u entries", nc);
    return 1;
}
static VkFramebuffer fb_obtain(const fbkey *k) {   // (the recording thread only)
    if (2 * (g_fbn + 1) > g_fbcap && !fb_grow()) { VRED_ONCE("framebuffer table: out of memory"); return VK_NULL_HANDLE; }
    uint64_t h = fb_hash(k); uint32_t i = (uint32_t)h & (g_fbcap - 1);
    for (; g_fbc[i].used; i = (i + 1) & (g_fbcap - 1)) if (g_fbc[i].h == h && !memcmp(&g_fbc[i].k, k, sizeof *k)) return g_fbc[i].fb;
    VkFramebufferAttachmentImageInfo ai[9];
    for (uint32_t a = 0; a < k->na; a++) ai[a] = (VkFramebufferAttachmentImageInfo){VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENT_IMAGE_INFO, NULL, k->a[a].fl, k->a[a].u, k->a[a].w, k->a[a].h, k->a[a].nl, k->a[a].nvf, k->a[a].vf};
    VkFramebufferAttachmentsCreateInfo fa = {VK_STRUCTURE_TYPE_FRAMEBUFFER_ATTACHMENTS_CREATE_INFO, NULL, k->na, ai};
    VkFramebufferCreateInfo ci = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .pNext = &fa, .flags = VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT, .renderPass = k->rp, .attachmentCount = k->na,
                                  .width = k->w, .height = k->h, .layers = k->layers};
    VkFramebuffer fb = VK_NULL_HANDLE; VkResult e = vk.vkCreateFramebuffer(V.dev, &ci, NULL, &fb);
    if (e) { VRED_ONCE("vkCreateFramebuffer %d", e); return VK_NULL_HANDLE; }
    g_fbc[i].k = *k; g_fbc[i].h = h; g_fbc[i].fb = fb; g_fbc[i].used = 1; g_fbn++;
    return fb;
}
static fbatt fb_att(const vka_img *im, uint32_t lv, uint32_t nl, VkFormat view) {
    fbatt a; memset(&a, 0, sizeof a);
    a.fl = im->cflags; a.u = im->usage; if (view != im->f.vk && (a.u & VK_IMAGE_USAGE_STORAGE_BIT)) a.u &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT;   // (as vka_view restricts an sRGB view)
    a.w = im->w >> lv ? im->w >> lv : 1; a.h = im->h >> lv ? im->h >> lv : 1; a.nl = nl;
    if (im->nvf) { a.nvf = im->nvf; memcpy(a.vf, im->vf, sizeof a.vf); } else { a.nvf = 1; a.vf[0] = view; }
    return a;
}
static void bcrt_flush(void);   // block-compressed render targets (below)
// DM_VK_PARTLOG: the depth state of the draws into a depth target in the part in progress, logged with the part's end (vka_rp_zstats); DM_VK_ZLOG=1 also logs each draw of a
// depth pass of at least DM_VK_ZLOG_MIN (default 4096) pixels a side and each such pass's begin and end (up to DM_VK_ZLOG_LINES lines, default 30000). For the Turnip LRZ hang
// (docs/reference/rendering.md "Turnip hangs in the first 3D frame of a cold run"): Turnip's LRZ is invalidated for the rest of a pass by a depth compare direction change
// and by depth writes with ALWAYS / NOT_EQUAL, and is affected by clears inside the pass, stencil, depth bias and discard
static struct { uint32_t nd, nt, nw, op[8], flips, naw, ns, nb, nrd, ncl, npb, nlc, nbk, nts; } g_zs;
static int g_zdir, g_zlog_pass; static uint32_t g_zlog_n, g_zpart_d;
// DM_VK_RT_LOG=<w>x<h> (diagnostic, live): every render pass whose render area is that size logs its begin (`rt log pass`: targets, load ops, clear values) and each
// draw in it (`rt log draw`: shaders, primitive, counts, indirect, raster / depth / stencil state, colour masks, blend, alpha test, viewport, scissor); draws a render
// condition skips into targets of that size (`rt log draw … skipped by a render condition`, vka_exec.c) and draws that end early (empty scissor, both faces culled). To
// see why a small pass (Ocarina of Time's 213x120 light-volume tiles) leaves its target as cleared. DM_VK_RT_LOG_LINES (live, default 400): lines in a run, only logged ones count
static uint32_t g_rtl_gen = UINT32_MAX, g_rtl_w, g_rtl_h, g_rtl_d; static int g_rtl_pass; static _Atomic int g_rtl_lines;
static int rtl_size(uint32_t w, uint32_t h) {
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != g_rtl_gen) { g_rtl_gen = g; g_rtl_w = g_rtl_h = 0; char b[64]; unsigned a, c; if (vka_env_str("DM_VK_RT_LOG", b, sizeof b) && sscanf(b, "%ux%u", &a, &c) == 2) { g_rtl_w = a; g_rtl_h = c; } }
    return g_rtl_w && w == g_rtl_w && h == g_rtl_h;
}
static int rtl_room(void) { int lim = VKA_ENV("DM_VK_RT_LOG_LINES", 400), n = atomic_load(&g_rtl_lines); while (n < lim) if (atomic_compare_exchange_weak(&g_rtl_lines, &n, n + 1)) return 1; return 0; }
static uint64_t key_of(const prog_t *p, int st) { vka_progsh ps; return p && vka_prog_shaders(p, &ps) && ps.sh[st] ? ps.sh[st]->key : 0; }   // DM_VK_RT_LOG
// A draw the replay does not record into a DM_VK_RT_LOG pass: why, with the bound programs' keys (vka_exec.c for render conditions)
void vka_rtlog_skip(const p_set_rt *rt, int has_rt, const vka_dstate *d, const char *why) {
    if (!has_rt || !rt) return;
    const tex_t *t = rt->n > 0 && rt->color[0] ? rt->color[0] : rt->depth; if (!t) return;
    if (!rtl_size(t->d.width, t->d.height) || !rtl_room()) return;
    uint64_t vka_frame(void);
    VLOG("rt log draw: frame %llu into %ux%u (colour 0 serial %llu): vertex %016llx mesh %016llx fragment %016llx %s", (unsigned long long)vka_frame(), t->d.width, t->d.height,
         (unsigned long long)t->serial, (unsigned long long)key_of(vka_bound_program(d, 0), 0), (unsigned long long)key_of(vka_bound_program(d, 7), 7), (unsigned long long)key_of(vka_bound_program(d, 1), 1), why);
}
static int zlog_room(void) { static int lim = -1; if (lim < 0) lim = VKA_ENV("DM_VK_ZLOG_LINES", 30000); return g_zlog_n < (uint32_t)lim && (g_zlog_n++, 1); }
void vka_rp_zstats(char *b, size_t n) {
    size_t k = (size_t)snprintf(b, n, "; depth draws %u: test %u write %u ops", g_zs.nd, g_zs.nt, g_zs.nw);
    for (int i = 0; i < 8 && k < n; i++) if (g_zs.op[i]) k += (size_t)snprintf(b + k, n - k, " %d:%u", i, g_zs.op[i]);
    if (k < n) snprintf(b + k, n - k, ", direction flips %u, writes with ALWAYS/NOT_EQUAL %u, stencil %u, bias %u, discard %u, clears in a pass %u, passes begun %u (%u with a depth clear), game barriers kept %u, timestamps in a pass %u",
                        g_zs.flips, g_zs.naw, g_zs.ns, g_zs.nb, g_zs.nrd, g_zs.ncl, g_zs.npb, g_zs.nlc, g_zs.nbk, g_zs.nts);
    memset(&g_zs, 0, sizeof g_zs); g_zpart_d = 0;
}
void vka_rp_note_ts(void) { if (R.on && R.df) g_zs.nts++; if (g_zlog_pass && zlog_room()) VLOG("zlog timestamp inside pass %llu", (unsigned long long)vka_n_rp); }
// Game barriers (OP_BARRIER) that came with a pass open: taken inside it (DM_VK_BAR_KEEP), ended it at once, ended it later at a draw that needed it (bar_hazard)
static uint64_t g_bar_in, g_bar_kept, g_bar_late;
int vka_rp_on(void) { return R.on; }
void vka_rp_end(void) {
    if (PC.n) pc_flush();
    if (!R.on) return;
    if (g_zlog_pass && zlog_room()) VLOG("zlog pass %llu end", (unsigned long long)vka_n_rp);
    g_zlog_pass = 0;
    vka_oq_pass_end();   // an occlusion query active in the pass ends inside it
    if (R.classic) vk.vkCmdEndRenderPass(g_cb); else vk.vkCmdEndRendering(g_cb);
    // Order attachment and graphics shader writes before later work.
    VkPipelineStageFlags src = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkAccessFlags acc = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    if (R.df || R.sf) { src |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT; acc |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT; }
    if (R.swrite) { src |= VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT; acc |= VK_ACCESS_SHADER_WRITE_BIT; }
    vka_barrier_stages(g_cb, src, acc, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    vka_fgui_pass_end(g_cb);   // the pre-UI / UI layer snapshots at their passes' ends (vka_fgui.c)
    vka_xp_ts(g_cb, 1);
    bcrt_flush();        // block-compressed targets drawn through shadows: their blocks back (bcrt_attach)
    ub_flush();          // inline uniform updates deferred during the pass: copied into placed guest RAM
    vka_tf_flush(g_cb);  // what the pass's draws captured by transform feedback: copied into the game's buffers (vka_tf.c)
    R.on = 0; vka_tex_feedback(NULL, NULL, 0);
    vka_crumb(g_cb, CR_PASS_END, (uint64_t)R.area.extent.width << 32 | R.area.extent.height);   // DM_VK_CRUMBS=2
    if (vka_nan_on()) vka_nan_pass(g_cb, R.cim, R.clv, R.cl0, R.nci);
}
// The format colour attachment im of the open pass is written in (its view's: a texture may share an image of another format of the same texel size), and its texture's
// serial; VK_FORMAT_UNDEFINED = not an attachment of the pass (vka_fgui.c)
VkFormat vka_rp_att_fmt(const vka_img *im, uint64_t *tex) {
    for (int i = 0; i < R.nci; i++) if (R.cim[i] == im) { if (tex) *tex = R.cts[i]; return R.cwf[i]; }
    if (tex) *tex = 0;
    return VK_FORMAT_UNDEFINED;
}
static void rt_peek(const char *what, int i, const tex_t *t, const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl);   // DM_VK_TEX_PEEK
static void rt_range(const vka_img *im, const view_t *v, int has_v, uint32_t *lv, uint32_t *l0, uint32_t *nl);
// Block-compressed textures as render targets. A GPU block encoder (agl's BC4 encoder; Ocarina of Time fills a 64x64x64 BC4 volume one depth plane a pass) draws into
// a BC texture through a view in an uncompressed format of the block's size (RGBA16UI for BC4's 8-byte blocks), one texel per 4x4 block: on the Switch the view's texels are
// the texture's blocks. Vulkan attaches no compressed image, so such a pass draws into an uncompressed shadow of blocks x blocks in the view's format (a texture of the
// replay's own, one per format, size and layer count), filled from the texture's level (or its layers, or a 3D texture's depth planes) by a copy before the pass and copied
// back after it (a texel of one is a block of the other). Partial edge blocks transfer through scratch storage so the compressed image region stays inside its mip.
// DM_VK_BC_RT=0: none (the earlier behaviour)
static int bc_fmt(const vka_fmt *f) { return f->bw > 1 || f->bh > 1; }   // (vka_tex.c compressed)
static struct { int fmt; uint32_t w, h, nl; uint16_t go; tex_t t; } g_bcsh[16]; static int g_nbcsh;   // (the recording thread only)
// go: the GOB order of the texture drawn through it (nvn_texdesc.gob_order): the shadow stands for that texture's blocks, so it takes its order
static vka_img *bcrt_shadow(int fmt, uint32_t w, uint32_t h, uint32_t nl, uint16_t go) {
    int k = 0; while (k < g_nbcsh && !(g_bcsh[k].fmt == fmt && g_bcsh[k].w == w && g_bcsh[k].h == h && g_bcsh[k].nl == nl && g_bcsh[k].go == go)) k++;
    if (k == g_nbcsh) {
        if (k == 16) { VRED_ONCE("block-compressed render targets: more than 16 shadow shapes: the rest are not drawn into"); return NULL; }
        tex_t *t = &g_bcsh[k].t; memset(t, 0, sizeof *t);
        t->d.target = nl > 1 ? NVN_TEXTURE_TARGET_2D_ARRAY : NVN_TEXTURE_TARGET_2D; t->d.format = (uint32_t)fmt; t->d.width = w; t->d.height = h; t->d.depth = nl; t->d.levels = 1; t->d.gob_order = go;
        nvn_tex_layout(&t->d, &t->L); t->serial = nvn_new_serial();
        g_bcsh[k].fmt = fmt; g_bcsh[k].w = w; g_bcsh[k].h = h; g_bcsh[k].nl = nl; g_bcsh[k].go = go; g_nbcsh++;
        VLOG("block-compressed render target: a shadow of %ux%u x%u in NVN format %#x (serial %llu)", w, h, nl, (unsigned)fmt, (unsigned long long)t->serial);
    }
    return vka_tex_get(&g_bcsh[k].t, g_cb);   // (looked up each time: the image may have been let go and made again)
}
static VkImageCopy bcrt_region(const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl, uint32_t bw, uint32_t bh, int back) {
    int is3d = im->d.target == NVN_TEXTURE_TARGET_3D;
    VkImageSubresourceLayers bc = {VK_IMAGE_ASPECT_COLOR_BIT, lv, is3d ? 0 : l0, is3d ? 1 : nl}, sh = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, nl};
    VkOffset3D bo = {0, 0, is3d ? (int32_t)l0 : 0}, so = {0, 0, 0};
    // The extent is in the source's texels: the compressed level's size copying in, the shadow's blocks copying back; a 3D texture's depth planes are the shadow's layers
    VkExtent3D ex = back ? (VkExtent3D){bw, bh, is3d ? nl : 1} : (VkExtent3D){bw * im->f.bw, bh * im->f.bh, is3d ? nl : 1};
    return back ? (VkImageCopy){sh, so, bc, bo, ex} : (VkImageCopy){bc, bo, sh, so, ex};
}
static void bcrt_copy(vka_img *im, vka_img *shadow, uint32_t lv, uint32_t l0, uint32_t nl,
                      uint32_t bw, uint32_t bh, vka_span tail, int back) {
    VkImageCopy rc = bcrt_region(im, lv, l0, nl, bw, bh, back);
    if (!tail.buf) {
        vk.vkCmdCopyImage(g_cb, back ? shadow->img : im->img, VK_IMAGE_LAYOUT_GENERAL,
                          back ? im->img : shadow->img, VK_IMAGE_LAYOUT_GENERAL, 1, &rc);
        return;
    }
    VkImageCopy forward = bcrt_region(im, lv, l0, nl, bw, bh, 0);
    VkBufferImageCopy bc = {.bufferOffset = tail.off, .imageSubresource = forward.srcSubresource,
        .imageOffset = forward.srcOffset, .imageExtent = {im->w >> lv ? im->w >> lv : 1, im->h >> lv ? im->h >> lv : 1, forward.extent.depth}};
    VkBufferImageCopy sh = {.bufferOffset = tail.off, .imageSubresource = forward.dstSubresource, .imageExtent = {bw, bh, 1}};
    vk.vkCmdCopyImageToBuffer(g_cb, back ? shadow->img : im->img, VK_IMAGE_LAYOUT_GENERAL, tail.buf, 1, back ? &sh : &bc);
    vka_barrier(g_cb);
    vk.vkCmdCopyBufferToImage(g_cb, tail.buf, back ? im->img : shadow->img, VK_IMAGE_LAYOUT_GENERAL, 1, back ? &bc : &sh);
}
// The shadow's view for colour target i of a pass, or VK_NULL_HANDLE (not this case, or it cannot: logged); *f the view's format, *shp the shadow
static VkImageView bcrt_attach(const p_set_rt *rt, int i, vka_img *im, const vka_fmt *f, uint32_t *w, uint32_t *h, uint32_t *nlo, vka_img **shp) {
    if (!VKA_ENV("DM_VK_BC_RT", 1) || !(rt->has_cview[i] && rt->cview[i].set_format) || !bc_fmt(&im->f) || f->kind >= 3 || bc_fmt(f) || f->bpb != im->f.bpb) return VK_NULL_HANDLE;
    uint32_t lv, l0, nl; rt_range(im, &rt->cview[i], rt->has_cview[i], &lv, &l0, &nl);
    if (lv >= im->levels || !nl || R.nbc == 8) return VK_NULL_HANDLE;
    uint32_t mw = im->w >> lv ? im->w >> lv : 1, mh = im->h >> lv ? im->h >> lv : 1;
    uint32_t bw = (mw + im->f.bw - 1) / im->f.bw, bh = (mh + im->f.bh - 1) / im->f.bh;
    vka_span tail = {0};
    if ((mw % im->f.bw || mh % im->f.bh) && !vka_scratch((VkDeviceSize)bw * bh * nl * im->f.bpb, im->f.bpb, &tail)) {
        VRED_ONCE("block-compressed render target: no scratch storage for the partial blocks at level %u", lv);
        return VK_NULL_HANDLE;
    }
    vka_img *sh = bcrt_shadow(rt->cview[i].format, bw, bh, nl, im->d.gob_order);
    if (!sh || !(sh->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) { VRED_ONCE("block-compressed render target: no shadow image of NVN format %#x: not drawn into", rt->cview[i].format); return VK_NULL_HANDLE; }
    if (!vka_tex_own(im, g_cb) || !vka_tex_own(sh, g_cb)) return VK_NULL_HANDLE;
    VkImageView v = vka_view(sh, f->view, nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, nl, NULL);
    if (!v) return VK_NULL_HANDLE;
    vka_barrier(g_cb);
    bcrt_copy(im, sh, lv, l0, nl, bw, bh, tail, 0);   // what the texture holds, for a pass that loads it or covers only part of it
    vka_barrier(g_cb);
    R.bc[R.nbc++] = (typeof(R.bc[0])){im, sh, lv, l0, nl, bw, bh, tail};
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VLOG("block-compressed render target: texture serial %llu (NVN format %#x, %ux%u level %u, layers or planes %u+%u) drawn through a %ux%u shadow in NVN format %#x",
        (unsigned long long)im->serial, im->d.format, mw, mh, lv, l0, nl, bw, bh, rt->cview[i].format);
    *w = bw; *h = bh; *nlo = nl; *shp = sh;
    return v;
}
static void bcrt_flush(void) {   // the shadows' blocks into their textures (after the pass's barrier)
    if (!R.nbc) return;
    for (int k = 0; k < R.nbc; k++) {
        const typeof(R.bc[0]) *a = &R.bc[k];
        bcrt_copy(a->im, a->sh, a->lv, a->l0, a->nl, a->bw, a->bh, a->tail, 1);
        vka_img_written(R.bc[k].im);
    }
    R.nbc = 0; vka_barrier(g_cb);
}
static void rt_range(const vka_img *im, const view_t *v, int has_v, uint32_t *lv, uint32_t *l0, uint32_t *nl) {
    *lv = has_v && v->set_levels ? v->base_level : 0;
    *l0 = has_v && v->set_layers ? v->min_layer : 0;
    if (!vka_img_lv(im, lv)) { *lv = im->levels; *nl = 0; return; }   // a level the image leaves out (a sparse texture's unmapped levels)
    uint32_t all = vka_img_slices(im, *lv);
    *nl = has_v && v->set_layers && v->nlayers ? v->nlayers : all - (*l0 < all ? *l0 : 0);
    if (*l0 + *nl > all) *nl = *l0 < all ? all - *l0 : 0;
}
// Targets a draw or clear did not fit a narrowed area of (vka_rp_area.h vka_rpa_miss): from a set's 2nd miss, it keeps the full area for the rest of the submission (each of the
// ink map's ~600 occlusion queries has its own scissor, so narrowing again would end the pass for every one)
static struct { rt_key k[VKA_RPA_MISS_MAX]; vka_rpa_miss m; } g_miss;
static uint64_t g_rpa_cut, g_rpa_drawend, g_rpa_clearend;   // passes narrowed, ended by a draw outside the area, by a clear outside it (vka_rp_area_stats)
static void rp_miss_reset(void) { vka_rpa_miss_reset(&g_miss.m); }   // a new submission starts the counts again (a later pass on those targets may narrow once more)
static int rp_miss_find(const rt_key *k) { for (int i = 0; i < VKA_RPA_MISS_MAX; i++) if (g_miss.m.n[i] && rt_key_same(&g_miss.k[i], k)) return i; return -1; }
static int rp_miss_held(const p_set_rt *rt, int has_rt) {   // targetless passes are never noted (rp_miss_note), so never held
    if (!has_rt) return 0;
    if (g_miss.m.hold_all) return 1;
    rt_key k = rt_key_of(rt, 1);
    return vka_rpa_miss_held(&g_miss.m, rp_miss_find(&k));
}
static void rp_miss_note(const rt_key *k) {
    if (!k->has) return;
    int slot = rp_miss_find(k), out = vka_rpa_miss_note(&g_miss.m, slot);
    if (out >= 0 && out != slot) g_miss.k[out] = *k;
}
// What a draw can reach (vka_rp_area.h): viewport 0 unless its fragments can spill past it (vp_unbound), and the scissor
static vka_rpa_draw rp_reach(const vka_dstate *d, const p_scissor *sc, int has_sc, int vp_unbound) {
    vka_rpa_draw r = {d->has_vp && !vp_unbound, {d->vp[0][0], d->vp[0][1], d->vp[0][2], d->vp[0][3]}, has_sc, {0, 0, 0, 0}};
    if (has_sc) { r.sc[0] = sc->x; r.sc[1] = sc->y; r.sc[2] = sc->w; r.sc[3] = sc->h; }
    return r;
}
// Whether a draw stays inside a narrowed renderArea (R.area_cut: the DM_VK_RP_AREA mode that narrowed it): a draw outside it ends the pass so the next one opens over its own area
static int rp_area_fits(const p_scissor *sc, int has_sc, const vka_dstate *d, const p_set_rt *rt, int has_rt, int vp_unbound) {
    if (!R.area_cut || d->rast_discard) return 1;
    if (R.area_cut == 1) {   // the scissor alone
        if (!has_sc) return 0;
        int64_t x1 = (int64_t)sc->x + sc->w, y1 = (int64_t)sc->y + sc->h;
        if (x1 > R.full_w) x1 = R.full_w; if (y1 > R.full_h) y1 = R.full_h;
        if (x1 <= (int64_t)R.area.extent.width && y1 <= (int64_t)R.area.extent.height) return 1;
    } else {
        vka_rpa_draw r = rp_reach(d, sc, has_sc, vp_unbound);
        if (vka_rpa_fits(&r, R.full_w, R.full_h, R.area.extent.width, R.area.extent.height)) return 1;
    }
    rt_key k = rt_key_of(rt, rt && has_rt); rp_miss_note(&k); g_rpa_drawend++;
    return 0;
}
void vka_rp_area_stats(char *b, size_t n, double frames) {   // with the replay statistics: the passes a frame narrowed by DM_VK_RP_AREA, and those a draw or clear outside the area ended
    static uint64_t c0, d0, k0; b[0] = 0;
    if (frames > 0 && (g_rpa_cut != c0 || g_rpa_drawend != d0 || g_rpa_clearend != k0))
        snprintf(b, n, "render areas (DM_VK_RP_AREA): %.1f passes a frame narrowed, %.1f ended by a draw outside the area, %.1f by a clear outside it",
                 (g_rpa_cut - c0) / frames, (g_rpa_drawend - d0) / frames, (g_rpa_clearend - k0) / frames);
    c0 = g_rpa_cut; d0 = g_rpa_drawend; k0 = g_rpa_clearend;
}
// Whether the pass's draws may be skipped while their pipeline is made in the background (DM_VK_PSO_ASYNC, vka_pso.c vka_pso_redrawn): only when the game drew every one of
// its targets in one of the two frames before (each frame's targets, and those it draws every other frame). A target it draws once and keeps (Unreal Engine 5's colour
// grading table, a 32x32x32 volume CombineLUTs fills when the post-process settings change) lost that draw for good: the tonemapper read zeros and Orbitals' menus were
// black. Such a pass waits for its pipeline, as without DM_VK_PSO_ASYNC. Called after each attachment's vka_img_written: wr_prev is the frame of its write before this one
static void pass_redrawn(vka_img *const *im, int n) {
    uint64_t vka_frame(void);
    uint64_t f = vka_frame(); int ok = 1;
    for (int i = 0; i < n && ok; i++) ok = im[i] && im[i]->wr_prev && f - im[i]->wr_prev <= 2;
    vka_pso_redrawn = ok;
}
// ---------- Fragment shading rate by pass (DM_VK_VRS) ----------
// With DM_VK_VRS=1 (restart; vka_dev.c; the default for a game whose profile has vrs_passes) the game's pipelines take the fragment shading rate as dynamic state, and each
// pass sets it as it begins: with DM_VK_VRS_COARSE=1 (live, off; the launcher's Lighter shading), DM_VK_VRS_RATE (live, default 2) pixels a side for a pass whose shape is one of
// DM_VK_VRS_PASSES (live, default the profile's vrs_passes; ',' or ';' between shapes written as the GPU profile prints them without the clears: "c0:97 d:130"
// is colour slot 0 of VkFormat 97 with a depth target of VkFormat 130), one pixel for every other pass. A fragment of 2x2 pixels runs the fragment shader once for the four:
// for passes whose picture varies slowly (lighting, translucency, blurs) at a quarter of their shading work
typedef struct { VkCommandBuffer cb; uint32_t s; } vrs_arg;
static void vrs_cmd(const void *a) {
    vrs_arg w; memcpy(&w, a, sizeof w);
    VkExtent2D e = {w.s, w.s}; VkFragmentShadingRateCombinerOpKHR ops[2] = {VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR, VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR};
    V.cmd_fsr(w.cb, &e, ops);
}
static uint64_t g_vrs_n, g_vrs_coarse;   // passes begun, those at a coarser rate (vka_vrs_stats)
static int vrs_listed(const char *list, const char *shape) {   // shape is one of list's entries, ',' or ';' between them (spaces around an entry ignored)
    size_t n = strlen(shape);
    for (const char *p = list; *p;) {
        while (*p == ' ' || *p == ';' || *p == ',') p++;
        const char *e = p; while (*e && *e != ';' && *e != ',') e++;
        const char *t = e; while (t > p && t[-1] == ' ') t--;
        if ((size_t)(t - p) == n && n && !memcmp(p, shape, n)) return 1;
        p = e;
    }
    return 0;
}
static void vrs_pass(const VkRenderingAttachmentInfo *ca, int n, int depth) {
    static uint32_t gen; static char list[512]; static int have;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != gen) { gen = g; if (!vka_env_str("DM_VK_VRS_PASSES", list, sizeof list)) snprintf(list, sizeof list, "%s", DM_GAME_VRS_PASSES); have = list[0] != 0; }
    uint32_t s = 1;
    if (have && VKA_ENV("DM_VK_VRS_COARSE", 0)) {
        char shape[128]; size_t bn = 0; shape[0] = 0;
        for (int i = 0; i < n && bn < sizeof shape; i++) if (ca[i].imageView) bn += (size_t)snprintf(shape + bn, sizeof shape - bn, "%sc%d:%d", bn ? " " : "", i, R.cf[i]);
        if (depth && bn < sizeof shape) snprintf(shape + bn, sizeof shape - bn, "%sd:%d", bn ? " " : "", R.df ? R.df : R.sf);
        if (vrs_listed(list, shape)) { int r = VKA_ENV("DM_VK_VRS_RATE", 2); s = r >= 4 ? 4 : r >= 2 ? 2 : 1; if (s > V.vrs_max) s = V.vrs_max; }
    }
    g_vrs_n++; g_vrs_coarse += s > 1;
    vrs_arg w = {g_cb, s}; if (!vka_enc_call(vrs_cmd, &w, sizeof w)) vrs_cmd(&w);
}
void vka_vrs_stats(char *b, size_t n, double frames) {   // with the replay statistics: the passes a frame shaded at a coarser rate
    static uint64_t n0, c0; b[0] = 0;
    if (V.vrs && frames > 0) snprintf(b, n, "fragment shading rate (DM_VK_VRS): %.1f of %.1f passes a frame coarser (DM_VK_VRS_RATE)", (g_vrs_coarse - c0) / frames, (g_vrs_n - n0) / frames);
    n0 = g_vrs_n; c0 = g_vrs_coarse;
}
// Opens the pass over the bound targets: 0 = it cannot (no target can be an attachment), logged
static uint8_t draw_rast_colors(const vka_shader *fs, const vka_dstate *d) {
    if (d->rast_discard || !fs || !fs->e) return 0;
    uint8_t writes = 0;
    for (unsigned i = 0; i < 8; i++)
        if ((fs->e->fout_mask >> i & 1) && ((d->chmask.mask >> (4 * i)) & fs->fcomp[i] & 15))
            writes |= 1u << i;
    return writes;
}

// On Qualcomm 512.676 a depth pass writing only FragDepth can lose its interpolants.
// Both a live colour output and a writable attachment are needed. Reuse an R8 image
// by size class so changing dynamic resolution does not allocate a new image each frame.
// The replay thread records these passes in order. The image is never sampled.
// The same drivers lose alpha-tested coverage in a pass without colour targets, a
// shadow map's (draw_body's masked depth prepasses): it takes the image as well.
static vka_img *depth_color_image(uint32_t w, uint32_t h) {
    static tex_t targets[16];
    unsigned i = 0;
    while ((1u << i) < w || (1u << i) < h) {
        if (++i == 16) return NULL;
    }
    tex_t *t = &targets[i];
    if (!t->serial) {
        t->d.target = NVN_TEXTURE_TARGET_2D; t->d.format = 0x01;   // R8_UNORM
        t->d.width = t->d.height = 1u << i; t->d.depth = t->d.levels = 1;
        t->d.gob_order = vka_gob_order();
        nvn_tex_layout(&t->d, &t->L);
        t->serial = nvn_new_serial();
    }
    vka_img *im = vka_tex_get(t, g_cb);
    return im && (im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) && vka_tex_own(im, g_cb) ? im : NULL;
}

static int mask_color_draw(const vka_shader *fs, const vka_dstate *d) {   // a depth draw whose pixel shader discards and has a colour output to keep alive
    return fs && fs->discards && !fs->depth_color && (fs->e->fout_mask & 1) && (fs->e->fout_types & 3) == DMSH_VK_TYPE_FLOAT && (fs->fcomp[0] & VK_COLOR_COMPONENT_R_BIT) &&
           d->ds.dt && d->ds.dw && !d->rast_discard;
}
static int rp_begin(const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const vka_dstate *d, int vp_unbound, const vka_shader *fs) {
    if (R.on) { if (rp_area_fits(sc, has_sc, d, rt, has_rt, vp_unbound)) return 1; vka_rp_end(); }   // a draw outside a narrowed area ends it (a SET_RT of other targets did already: draw_body)
    if (vka_ind_split()) { void vka_part_split(void); vka_part_split(); }   // DM_VK_IND_PEEK=4: the work before this pass in a part of its own (ind_peek)
    if (PC.n && !rt_same(rt, has_rt, &PC.rt)) pc_flush();                                 // clears of other targets: done before
    VkRenderingAttachmentInfo ca[8], da = {0}, sa; uint32_t w = UINT32_MAX, h = UINT32_MAX, layers = UINT32_MAX, samples = 0;
    vka_img *fb_im[9]; uint32_t fb_lv[9]; int nfb = 0;   // the attachments' images and levels (vka_tex_feedback)
    vka_img *s_im[9] = {0}; uint32_t s_lv[9] = {0}, s_nl[9] = {0};   // per colour slot and the depth / stencil target (8): for a classic pass's framebuffer
    memset(&R, 0, sizeof R);
    R.rt = rt_key_of(rt, has_rt);
    int n = has_rt ? (rt->n < 8 ? rt->n : 8) : 0;
    // Even with guest colour targets bound, zero write masks trigger the same
    // driver path. Finish their clears and keep only their bounds for this draw.
    int depth_color = has_rt && rt->depth && fs && fs->depth_color && d->ds.dt && d->ds.dw && !d->rast_discard;
    if (depth_color && n) {
        vka_img *z = vka_tex_get(rt->depth, g_cb);
        if (z && (z->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) && z->samples == 1) {
            uint32_t lv, l0, nl;
            rt_range(z, &rt->dview, rt->has_dview, &lv, &l0, &nl);
            if (nl == 1) {
                if (PC.n) pc_flush();
                for (int i = 0; i < n; i++) if (rt->color[i]) {
                    vka_img *im = vka_tex_get(rt->color[i], g_cb);
                    if (!im) continue;
                    rt_range(im, &rt->cview[i], rt->has_cview[i], &lv, &l0, &nl);
                    if (!nl) continue;
                    uint32_t cw = im->w >> lv, ch = im->h >> lv;
                    if (cw < w) w = cw ? cw : 1;
                    if (ch < h) h = ch ? ch : 1;
                }
                n = 0;
            }
        }
    }
    // Qualcomm 512.676 can corrupt loaded colours outside the draw when an unused
    // attachment sits between fragment outputs. Leave that slot empty. A later
    // writer reopens the pass via R.omitted. Keep pending clears on their targets.
    uint8_t gaps = V.qcom_old && n >= 3 && !PC.n ? vka_rp_color_gaps(draw_rast_colors(fs, d) & ((1u << n) - 1)) : 0;
    for (int i = 0; i < n; i++) {
        ca[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        R.cf[i] = VK_FORMAT_UNDEFINED;
        const tex_t *t = rt->color[i]; if (!t) continue;
        vka_img *im = vka_tex_get(t, g_cb); vka_fmt f;
        if (!im || !vka_fmt_of(rt->has_cview[i] && rt->cview[i].set_format ? rt->cview[i].format : t->d.format, &f)) continue;
        if (im->m.z == VKA_ZSHARE_LINEAR && !vka_tex_own(im, g_cb)) continue;   // the linear image has no attachment usage
        if (!(im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || f.kind >= 3) {
            uint32_t bw, bh, bnl; vka_img *sh = NULL; VkImageView bv = f.kind < 3 ? bcrt_attach(rt, i, im, &f, &bw, &bh, &bnl, &sh) : VK_NULL_HANDLE;
            if (bv) {   // a block-compressed texture drawn into through an uncompressed view: its shadow (bcrt_attach)
                ca[i].imageView = bv; R.cf[i] = f.view; R.ckind[i] = f.kind; samples = 1; fb_im[nfb] = sh; fb_lv[nfb++] = 0; s_im[i] = sh; s_lv[i] = 0; s_nl[i] = bnl;
                R.cnl[i] = bnl; R.cext[i] = (VkExtent2D){bw, bh};
                if (bw < w) w = bw; if (bh < h) h = bh; if (bnl < layers) layers = bnl;
                rt_peek("compressed colour", i, t, im, R.bc[R.nbc - 1].lv, R.bc[R.nbc - 1].l0, bnl);
                continue;
            }
            VRED_ONCE("colour target %d (format %#x) cannot be a Vulkan colour attachment: not drawn into", i, t->d.format); rt_peek("refused colour", i, t, im, 0, 0, 0); continue; }
        if (im->depth > 1 && !(im->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) continue;   // its slices are drawn into through 2D-array views (img_create)
        uint32_t lv, l0, nl; rt_range(im, &rt->cview[i], rt->has_cview[i], &lv, &l0, &nl);
        if (lv >= im->levels || !nl) continue;
        if (samples && im->samples != samples) { VRED_ONCE("colour targets of different sample counts"); continue; }
        if (gaps & (1u << i)) {
            // The bound level still limits the render area even without a store.
            uint32_t lw = im->w >> lv, lh = im->h >> lv;
            if (lw < w) w = lw ? lw : 1;
            if (lh < h) h = lh ? lh : 1;
            if (nl < layers) layers = nl;
            R.omitted |= 1u << i;
            continue;
        }
        if (!vka_tex_own(im, g_cb)) continue;
        VkImageView v = vka_view(im, f.view, nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, lv, 1, l0, nl, NULL);
        if (!v) continue;
        ca[i].imageView = v; R.cf[i] = f.view; R.ckind[i] = f.kind; samples = im->samples; fb_im[nfb] = im; fb_lv[nfb++] = lv; s_im[i] = im; s_lv[i] = lv; s_nl[i] = nl;
        R.cwf[R.nci] = vkfl_has(&im->fl, im->f.vk, f.view) ? f.view : im->f.vk; R.cts[R.nci] = t->serial;   // (vka_view: a format outside the image's list is viewed in the image's own)
        R.cim[R.nci] = im; R.clv[R.nci] = lv; R.cl0[R.nci++] = l0;
        rt_peek("colour", i, t, im, lv, l0, nl);
        uint32_t lw = im->w >> lv ? im->w >> lv : 1, lh = im->h >> lv ? im->h >> lv : 1;
        R.cnl[i] = nl; R.cext[i] = (VkExtent2D){lw, lh};
        if (lw < w) w = lw; if (lh < h) h = lh; if (nl < layers) layers = nl;
        vka_img_color_written(im, lv);   // (the level: a block-linear texture's rendered mips are written back into its storage, vka_tex.c)
    }
    // Breath of the Wild binds duplicate pairs in shrine passes. Forward clears in
    // their original order before deciding which can become load operations.
    uint8_t grouped = 0;
    for (int i = 0; i + 1 < n; i++) if (ca[i].imageView && !(grouped & (1u << i))) {
        uint8_t views = 1u << i;
        for (int j = i + 1; j < n; j++) if (ca[j].imageView == ca[i].imageView) views |= 1u << j;
        if (views == (1u << i)) continue;
        grouped |= views;
        int owner = vka_rp_color_owner(views, draw_rast_colors(fs, d));
        if (owner < 0) continue;
        for (int j = i; j < n; j++) if (j != owner && (views & (1u << j))) {
            for (int k = 0; k < PC.n; k++) if (PC.c[k].ci == j) PC.c[k].ci = owner;
            ca[j].imageView = VK_NULL_HANDLE;
            R.cf[j] = VK_FORMAT_UNDEFINED;
            R.omitted |= 1u << j;
        }
    }
    R.ncolor = (uint32_t)n;
    VkRenderingAttachmentInfo *dp = NULL, *sp = NULL;
    if (has_rt && rt->depth) {
        vka_img *im = vka_tex_get(rt->depth, g_cb);
        if (im && im->f.kind >= 3 && (im->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) && (!samples || im->samples == samples)) {
            uint32_t lv, l0, nl; rt_range(im, &rt->dview, rt->has_dview, &lv, &l0, &nl);
            VkImageView v = lv < im->levels && nl && vka_tex_own(im, g_cb) ? vka_view(im, im->f.vk, nl > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, im->aspect, lv, 1, l0, nl, NULL) : VK_NULL_HANDLE;
            if (v) {
                da = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = v, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
                if (im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) { dp = &da; R.df = im->f.vk; }
                if (im->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) { sp = &da; R.sf = im->f.vk; }
                samples = im->samples; fb_im[nfb] = im; fb_lv[nfb++] = lv; s_im[8] = im; s_lv[8] = lv; s_nl[8] = nl;
                uint32_t lw = im->w >> lv ? im->w >> lv : 1, lh = im->h >> lv ? im->h >> lv : 1;
                R.dnl = nl; R.dext = (VkExtent2D){lw, lh};
                rt_peek("depth", 0, rt->depth, im, lv, l0, nl);
                if (lw < w) w = lw; if (lh < h) h = lh; if (nl < layers) layers = nl;
                vka_img_written(im);
            }
        } else if (im) VRED_ONCE("depth target (format %#x) cannot be a Vulkan depth attachment: drawn without depth", rt->depth->d.format);
    }
    pass_redrawn(fb_im, nfb);
    if (w == UINT32_MAX) {   // no attachment at all (rasterizer discard, or targets Vulkan cannot take): the viewport's size, for side effects
        if (!d->has_vp) { VRED_ONCE("a draw with no render target and no viewport: skipped"); return 0; }
        w = (uint32_t)fabsf(d->vp[0][2]); h = (uint32_t)fabsf(d->vp[0][3]); if (!w) w = 1; if (!h) h = 1; layers = 1;
    }
    R.full_w = w; R.full_h = h; R.area_cut = 0;
    uint32_t aw = w, ah = h;
    if (R.nci == 1 && !R.clv[0] && !R.cl0[0] && vka_fit_active(&R.cim[0]->fit, vka_exec_frame())) {
        R.fit = R.cim[0]->fit.window;
        uint32_t right = R.fit.x + R.fit.dw, bottom = R.fit.y + R.fit.dh;
        if (right < aw) aw = right;
        if (bottom < ah) ah = bottom;
        static int last_w, last_h;
        if (last_w != R.fit.w || last_h != R.fit.h) {
            last_w = R.fit.w; last_h = R.fit.h;
            VLOG("NDSR display fit: window draws %dx%d -> %dx%d, area %ux%u", R.fit.w, R.fit.h, R.fit.dw, R.fit.dh, aw, ah);
        }
    }
    // A pass that loads its attachments (no pending clears) over a large target bounds its renderArea to the far corner of what its first draw reaches, so a tiler loads and
    // stores only those pixels (DM_VK_RP_AREA). 1 (default): targets of at least 16M pixels (Splatoon Raiders' 6400x6400 ink map) and a scissor covering at most half of them.
    // 2: targets of at least 1M pixels and viewport 0 intersected with the scissor covering at most three quarters of them (vka_rp_area.h: ELDEN RING's 1152x648 dynamic
    // resolution inside 1920x1080). A later draw or clear outside the area ends the pass; targets with two such misses in a submission keep the whole target for the rest of it
    int mode = VKA_ENV("DM_VK_RP_AREA", 1);
    if (!R.fit.dw && mode > 0 && !PC.n && !d->rast_discard && (uint64_t)w * h >= (mode == 1 ? 16ull << 20 : 1ull << 20) && !rp_miss_held(rt, has_rt)) {
        if (mode == 1 && has_sc) {
            int64_t x0 = sc->x < 0 ? 0 : sc->x, y0 = sc->y < 0 ? 0 : sc->y, x1 = (int64_t)sc->x + sc->w, y1 = (int64_t)sc->y + sc->h;
            if (x1 > w) x1 = w; if (y1 > h) y1 = h;
            if (x1 > x0 && y1 > y0 && (uint64_t)x1 * y1 * 2 <= (uint64_t)w * h && ((uint32_t)x1 < w || (uint32_t)y1 < h)) {
                aw = (uint32_t)x1; ah = (uint32_t)y1; R.area_cut = 1;
            }
        } else if (mode >= 2) { vka_rpa_draw r = rp_reach(d, sc, has_sc, vp_unbound); if (vka_rpa_cut(&r, w, h, &aw, &ah)) R.area_cut = 2; }
        if (R.area_cut) g_rpa_cut++;
    }
    R.area = (VkRect2D){{0, 0}, {aw, ah}}; R.layers = layers; R.samples = samples ? samples : 1;
    // The pending clears of these targets (PC): loadOp CLEAR when one covers its attachment and the attachment is the render area, else vkCmdClearAttachments once the pass
    // begins when the rectangle is inside the render area and the attachment has the pass's layers, else outside before it begins
    int nlate = 0; vka_pclear *late[NPC];
    unsigned char cleared[NPC] = {0};
    sa = da;
    for (int k = 0; k < PC.n; k++) {
        vka_pclear *c = &PC.c[k]; int ci = c->ci;
        int att = ci >= 0 ? ci < n && ca[ci].imageView && R.cnl[ci] == layers && R.cnl[ci] == c->nl
                          : R.dnl == layers && R.dnl == c->nl && (!(c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) || dp) && (!(c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) || sp);
        VkExtent2D e = ci >= 0 ? (ci < 8 ? R.cext[ci] : (VkExtent2D){0, 0}) : R.dext;
        int whole = att && !c->rc.offset.x && !c->rc.offset.y && c->rc.extent.width == w && c->rc.extent.height == h && e.width == w && e.height == h;
        int inarea = att && (uint32_t)c->rc.offset.x + c->rc.extent.width <= aw && (uint32_t)c->rc.offset.y + c->rc.extent.height <= ah;
        if (R.fit.dw && !inarea) { vka_clear_outside(c); continue; }
        if (whole && !nlate) {   // (after a late one it would come first: late too)
            if (ci >= 0) { ca[ci].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; ca[ci].clearValue = c->in; }
            else { if (c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) { da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; da.clearValue.depthStencil.depth = c->in.depthStencil.depth; }
                   if (c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) { sa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; sa.clearValue.depthStencil.stencil = c->in.depthStencil.stencil; } }
        } else if (inarea) late[nlate++] = c;
        else { vka_clear_outside(c); continue; }
        if (c->whole && c->fmt == c->im->f.vk) cleared[k] = 1;
        if (ci < 0) { if (c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) R.zwrote = 1; if (c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) R.swrote = 1; }   // the pass writes the plane (draw_body's feedback rule)
    }
    if (sp) sp = &sa;
    if ((dp || sp) && VKA_ENV("DM_VK_LRZ_TOUCH", 0)) vka_lrz_touch(g_cb, s_im[8], dp && da.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD);   // Adreno LRZ (vka_tex.c), outside the pass
    #undef INAREA
    #undef WHOLE
    int mask_color = V.qcom_old && has_rt && !rt->n && mask_color_draw(fs, d);
    // From the pass's first draw where an earlier pass on this depth image came to need it: taken in the middle, it splits the depth pass, and the driver then
    // runs the colour pass that tests against that depth slower (Yoshi and the Mysterious Book, Chapter 1's page: 23.8 ms, 20.2 with the pass whole)
    if (V.qcom_old && has_rt && !rt->n && s_im[8] && layers == 1 && samples == 1) {
        if (mask_color) s_im[8]->maskcolor = 1;
        else mask_color = s_im[8]->maskcolor && !depth_color && VKA_ENV("DM_VK_MASK_COLOR_FIRST", 1);
    }
    if ((depth_color || mask_color) && !n && R.df != VK_FORMAT_UNDEFINED && layers == 1 && samples == 1) {
        if (depth_color) R.depth_color = s_im[8]->fragdepth = 1;   // restore guest targets on the next colour draw even if allocation fails
        else R.mask_color = 1;
        vka_img *im = depth_color_image(w, h);
        VkImageView view = im ? vka_view(im, im->f.view, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, NULL) : VK_NULL_HANDLE;
        if (view) {
            ca[0] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view,
                .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE};
            R.ncolor = n = 1; R.cf[0] = im->f.view;
            s_im[0] = im; s_nl[0] = 1;
        } else VRED_ONCE("no colour attachment for the depth-only driver workaround");
    }
    R.fragdepth = dp && s_im[8]->fragdepth;
    vka_tex_feedback(fb_im, fb_lv, nfb);
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = R.area, .layerCount = layers, .colorAttachmentCount = (uint32_t)n, .pColorAttachments = ca,
                          .pDepthAttachment = dp, .pStencilAttachment = sp};
    if (vka_gp_active) {   // DM_VK_GPUPROF: what the pass is, for the step it ends
        char b[96]; size_t bn = (size_t)snprintf(b, sizeof b, "%ux%ux%u", w, h, layers);
        for (int i = 0; i < n && bn < sizeof b; i++) if (ca[i].imageView) bn += (size_t)snprintf(b + bn, sizeof b - bn, " c%d:%d%s", i, R.cf[i], ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "C" : "");
        if (dp || sp) snprintf(b + bn, bn < sizeof b ? sizeof b - bn : 0, " d:%d%s", R.df ? R.df : R.sf, (dp ? dp : sp)->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "C" : "");
        vka_gp_pass(b);
    }
    R.classic = 0;
    if (vka_classic_rp()) {   // DM_VK_CLASSIC_RP: the same pass as a VkRenderPass with an imageless framebuffer
        rpkey k; memset(&k, 0, sizeof k); fbkey fk; memset(&fk, 0, sizeof fk);
        VkImageView views[9]; VkClearValue cv[9]; uint32_t na = 0;
        k.n = (uint32_t)n; k.samples = R.samples;
        for (int i = 0; i < n; i++) {
            if (!ca[i].imageView) { k.cf[i] = VK_FORMAT_UNDEFINED; continue; }
            k.cf[i] = R.cf[i]; if (ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) k.clear |= 1u << i;
            fk.a[na] = fb_att(s_im[i], s_lv[i], s_nl[i], R.cf[i]); views[na] = ca[i].imageView; cv[na++] = ca[i].clearValue;
        }
        if (dp || sp) {
            k.ds = R.df ? R.df : R.sf; k.d = dp != NULL; k.s = sp != NULL;
            if (dp && dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) k.clear |= 1u << 8; if (sp && sp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) k.clear |= 1u << 9;
            fk.a[na] = fb_att(s_im[8], s_lv[8], s_nl[8], k.ds); views[na] = da.imageView;
            cv[na].depthStencil.depth = da.clearValue.depthStencil.depth; cv[na++].depthStencil.stencil = sa.clearValue.depthStencil.stencil;
        }
        VkRenderPass rp = rp_obtain(&k, VKRL_PASS);
        fk.rp = rp; fk.w = w; fk.h = h; fk.layers = layers; fk.na = na;
        VkFramebuffer fb = rp ? fb_obtain(&fk) : VK_NULL_HANDLE;   // (none only when the driver refused one: the pass falls back to dynamic rendering, logged red)
        if (fb) {
            VkRenderPassAttachmentBeginInfo ab = {VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO, NULL, na, views};
            VkRenderPassBeginInfo rb = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .pNext = na ? &ab : NULL, .renderPass = rp, .framebuffer = fb, .renderArea = R.area, .clearValueCount = na, .pClearValues = cv};
            vk.vkCmdBeginRenderPass(g_cb, &rb, VK_SUBPASS_CONTENTS_INLINE); R.classic = 1;
        }
    }
    if (dp) {   // DM_VK_XP_TS bit 4, narrowed by DM_VK_XP_TS_SEL (experiment): 1 only when the depth image differs from the last depth pass's, 2 only with a depth clear
                // at the begin, 4 only after a depth pass of at least 8192 pixels a side (each set bit must hold)
        static const vka_img *last; static uint32_t lastw; int sel = VKA_ENV("DM_VK_XP_TS_SEL", 0); const vka_img *cur = s_im[8];
        if ((!(sel & 1) || cur != last) && (!(sel & 2) || dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) && (!(sel & 4) || lastw >= 8192)) vka_xp_ts(g_cb, 4);
        last = cur; lastw = w;
    }
    if (!R.classic) vk.vkCmdBeginRendering(g_cb, &ri);
    if (V.vrs) vrs_pass(ca, n, dp || sp);   // the pass's fragment shading rate (DM_VK_VRS)
    R.on = 1; vka_n_rp++;
    if (g_dyn_filter == 2) vka_dyn_invalidate();   // DM_VK_DYN_FILTER=2: reset every cached state at each pass
    else if (V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY) dy_forget_ds();   // the driver can drop depth and stencil state when rendering begins
    g_zdir = 0;
    if (dp) { g_zs.npb++; if (dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR) g_zs.nlc++; for (int k = 0; k < nlate; k++) if (late[k]->asp & VK_IMAGE_ASPECT_DEPTH_BIT) g_zs.ncl++; }
    g_rtl_pass = rtl_size(w, h); g_rtl_d = 0;
    vka_fgui_pass_begin(n > 0 && has_rt && rt->color[0] ? rt->color[0]->serial : 0, w, h);   // DM_FG_UI_T2T_LOG
    if (g_rtl_pass && rtl_room()) {   // DM_VK_RT_LOG: the pass's targets
        char b[600]; size_t bn = 0;
        for (int i = 0; i < n && bn < sizeof b; i++) if (ca[i].imageView) {
            const VkClearColorValue *c = &ca[i].clearValue.color;
            bn += (size_t)snprintf(b + bn, sizeof b - bn, " c%d serial %llu VkFormat %d %s", i, has_rt && rt->color[i] ? (unsigned long long)rt->color[i]->serial : 0ull, R.cf[i],
                                   ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "LOAD");
            if (ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && bn < sizeof b) bn += (size_t)snprintf(b + bn, sizeof b - bn, " (%g %g %g %g / %08x %08x %08x %08x)", c->float32[0], c->float32[1], c->float32[2], c->float32[3],
                                                                                          c->uint32[0], c->uint32[1], c->uint32[2], c->uint32[3]);
        }
        if (dp && bn < sizeof b) bn += (size_t)snprintf(b + bn, sizeof b - bn, " depth serial %llu VkFormat %d %s %g", rt->depth ? (unsigned long long)rt->depth->serial : 0ull, R.df,
                                                      dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "LOAD", dp->clearValue.depthStencil.depth);
        if (sp && bn < sizeof b) snprintf(b + bn, sizeof b - bn, " stencil %s %u", sp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "LOAD", sp->clearValue.depthStencil.stencil);
        uint64_t vka_frame(void);
        VLOG("rt log pass %llu begin: frame %llu %ux%ux%u, %d late clears:%s", (unsigned long long)vka_n_rp + 1, (unsigned long long)vka_frame(), w, h, layers, nlate, b);
    }
    { static int zl = -1, zmin; if (zl < 0) { zl = VKA_ENV("DM_VK_ZLOG", 0); zmin = VKA_ENV("DM_VK_ZLOG_MIN", 4096); }
      g_zlog_pass = zl && dp && w >= (uint32_t)zmin && h >= (uint32_t)zmin;
      if (g_zlog_pass && zlog_room()) VLOG("zlog pass %llu begin %ux%ux%u depth serial %llu VkFormat %d %s, %d late clears, %d colour targets, stencil %d, %s", (unsigned long long)vka_n_rp, w, h, layers,
                                           (unsigned long long)rt->depth->serial, R.df, dp->loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "CLEAR" : "LOAD", nlate, n, sp != NULL, R.classic ? "render pass" : "dynamic rendering"); }
    for (int k = 0; k < nlate; k++) { VkClearAttachment c = {late[k]->asp, late[k]->ci >= 0 ? (uint32_t)late[k]->ci : 0, late[k]->in}; VkClearRect cr = {late[k]->rc, 0, layers}; vk.vkCmdClearAttachments(g_cb, 1, &c, 1, &cr); }
    for (int k = 0; k < PC.n; k++) if (cleared[k]) {
        const vka_pclear *c = &PC.c[k];
        vka_tex_cleared(c->im, c->asp, c->lv, c->l0, c->nl);
    }
    R.rt_cont = PC.rt_cont; PC.n = 0; PC.rt_cont = 0;   // a SET_RT of these targets after the clears: as one continuing the pass (draw_body)
    return 1;
}
int vka_pass_keep(void) { return g_pass_keep; }
void vka_rp_set_rt(const p_set_rt *rt) {
    if (R.on && rt && rt_same(rt, 1, &R.rt)) R.rt_cont = 1;
    else if (!R.on && PC.n && rt && rt_same(rt, 1, &PC.rt)) PC.rt_cont = 1;
}
// A game barrier (nvnCommandBufferBarrier) with a draw pass open. NVN orders the work before it against the work after it (ORDER_PRIMITIVES / ORDER_FRAGMENTS, the cache
// invalidations); the replay used to end the pass there and record a full barrier, so every barrier between draws into the same targets cost a pass end, a store and a
// load of every attachment on a tiler (the next draw reopens it with LOAD). Inside a pass Vulkan already keeps the attachment writes of draws in rasterization order, so
// what a barrier between two draws of one pass can order is: memory the earlier draws wrote with shader stores (the pass then ends at once, as nvn_mtl.m's OP_BARRIER
// does for a pass with shader writes), and an attachment of the pass that a later draw samples (a feedback read: the pass ends before that draw, bar_hazard). Everything
// else the draws read was written before the pass began, behind the barrier that ended what wrote it. DM_VK_BAR_KEEP=1 takes such barriers inside the pass (live;
// default 0 until phone-checked); the counts are in the replay statistics line either way
int vka_rp_game_barrier(uint32_t bits) {
    (void)bits;
    if (!R.on) return 0;
    g_bar_in++;
    if (R.swrite || !VKA_ENV("DM_VK_BAR_KEEP", 1)) return 0;
    R.bar_pending = 1; g_bar_kept++;
    if (R.df) g_zs.nbk++;
    if (g_zlog_pass && zlog_room()) VLOG("zlog game barrier %#x kept inside pass %llu", bits, (unsigned long long)vka_n_rp);
    return 1;
}
void vka_rp_bar_stats(char *b, size_t n, double frames) {
    static uint64_t i0, k0, l0;
    if (frames <= 0 || g_bar_in == i0) { if (n) b[0] = 0; i0 = g_bar_in; k0 = g_bar_kept; l0 = g_bar_late; return; }
    snprintf(b, n, "game barriers inside a draw pass per frame: %.1f, %.1f taken inside it (DM_VK_BAR_KEEP), %.1f of those ended it later at a draw sampling its targets or writing memory",
             (g_bar_in - i0) / frames, (g_bar_kept - k0) / frames, (g_bar_late - l0) / frames);
    i0 = g_bar_in; k0 = g_bar_kept; l0 = g_bar_late;
}
int vka_rp_is_open(void) { return R.on; }
int vka_rp_open_for(const p_set_rt *rt, int has_rt) { return R.on && rt_same(rt, has_rt, &R.rt); }
// The open pass has a depth or stencil attachment; *w, *h: its render area (vka_exec.c chunk_check: a pass ended to split a submission is begun again with LOAD)
int vka_rp_depth(uint32_t *w, uint32_t *h) { if (w) *w = R.area.extent.width; if (h) *h = R.area.extent.height; return R.on && (R.df || R.sf); }
// The draw about to come may start a new part of the submission: no pass is open over its targets and no clear waits for them (an open pass over other targets ends at it anyway)
int vka_rp_split_ok(const p_set_rt *rt, int has_rt) { return R.on ? !rt_same(rt, has_rt, &R.rt) : PC.n ? has_rt && !rt_same(rt, has_rt, &PC.rt) : 1; }
void vka_draw_cb_switch(VkCommandBuffer cb) { g_cb = cb; vka_dyn_invalidate(); }   // the submission goes on in another command buffer (vka_exec.c chunk): its bound state is gone
// Before a clear of these targets records anything (vka_tex_get may record a first upload): a pass over other targets ends, pending clears of other targets are done
void vka_rp_prep_clear(const p_set_rt *rt, int has_rt) {
    if (R.on) { if (!rt_same(rt, has_rt, &R.rt)) vka_rp_end(); }
    else if (PC.n && !rt_same(rt, has_rt, &PC.rt)) pc_flush();
}
// A clear of one of the bound targets (colour index ci, or depth / stencil when ci < 0) inside the render pass: an open pass over the same targets takes it as
// vkCmdClearAttachments (rasterization-ordered with its draws), a closed one opens over them with it (loadOp CLEAR). 0 = not here: the caller ends the pass and clears outside.
// rc is in the attachment's level (the scissored part), nl the layers the clear names: they must be the attachment's own, within the render area
int vka_rp_clear(const p_set_rt *rt, int has_rt, const vka_dstate *d, const vka_pclear *c) {
    (void)d;
    if (!g_cb || !has_rt || !draws_on()) return 0;
    if (R.on && !rt_same(rt, has_rt, &R.rt)) return 0;
    if (!R.on) {
        if (PC.n && (!rt_same(rt, has_rt, &PC.rt) || PC.n == NPC)) pc_flush();
        if (!PC.n) PC.rt = rt_key_of(rt, has_rt);
        PC.c[PC.n++] = *c;
        return 1;
    }
    int ci = c->ci; uint32_t nl = c->nl; VkRect2D rc = c->rc;
    if (ci >= 0 ? ci >= 8 || !R.cf[ci] || R.cnl[ci] != nl || nl != R.layers : ((c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) && !R.df) || ((c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) && !R.sf) || R.dnl != nl || nl != R.layers) return 0;
    if ((uint32_t)rc.offset.x + rc.extent.width > R.area.extent.width || (uint32_t)rc.offset.y + rc.extent.height > R.area.extent.height) {
        if (R.area_cut) { rp_miss_note(&R.rt); g_rpa_clearend++; }
        return 0;
    }
    if (ci < 0) {   // a depth / stencil plane draws of the pass sampled: cleared outside, after them (a write after a sample, as draw_body's feedback rule)
        unsigned cw = ((c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) ? VKDS_DEPTH : 0) | ((c->asp & VK_IMAGE_ASPECT_STENCIL_BIT) ? VKDS_STENCIL : 0);
        if (VKA_ENV("DM_VK_ZS_SPLIT", 1) ? vkds_end(0, 0, cw, 0, (unsigned)R.dread) : cw && R.dread) return 0;
        if (cw & VKDS_DEPTH) R.zwrote = 1; if (cw & VKDS_STENCIL) R.swrote = 1;
    }
    VkClearAttachment ca = {c->asp, ci >= 0 ? (uint32_t)ci : 0, c->in}; VkClearRect cr = {rc, 0, nl};
    vka_oq_pass_end();   // a clear adds no samples on NVN: outside any occlusion query (the next draw begins another)
    vk.vkCmdClearAttachments(g_cb, 1, &ca, 1, &cr);
    if (c->whole && c->fmt == c->im->f.vk) vka_tex_cleared(c->im, c->asp, c->lv, c->l0, c->nl);
    if (c->asp & VK_IMAGE_ASPECT_DEPTH_BIT) { g_zs.ncl++; if (g_zlog_pass && zlog_room()) VLOG("zlog depth clear inside pass %llu: %.6f at %d,%d %ux%u", (unsigned long long)vka_n_rp, c->in.depthStencil.depth, rc.offset.x, rc.offset.y, rc.extent.width, rc.extent.height); }
    return 1;
}

// ---------- Formats and fixed-function mappings ----------
// NVN vertex formats 0x01-0x30: four rows (1-4 components) of {UNORM8, SNORM8, UINT8, SINT8, FLOAT16, UNORM16, SNORM16, UINT16, SINT16, FLOAT32, UINT32, SINT32}
#define VF(n, s) VK_FORMAT_##n##_##s
static const VkFormat VROW[4][12] = {
    {VF(R8, UNORM), VF(R8, SNORM), VF(R8, UINT), VF(R8, SINT), VF(R16, SFLOAT), VF(R16, UNORM), VF(R16, SNORM), VF(R16, UINT), VF(R16, SINT), VF(R32, SFLOAT), VF(R32, UINT), VF(R32, SINT)},
    {VF(R8G8, UNORM), VF(R8G8, SNORM), VF(R8G8, UINT), VF(R8G8, SINT), VF(R16G16, SFLOAT), VF(R16G16, UNORM), VF(R16G16, SNORM), VF(R16G16, UINT), VF(R16G16, SINT), VF(R32G32, SFLOAT), VF(R32G32, UINT), VF(R32G32, SINT)},
    {VF(R8G8B8, UNORM), VF(R8G8B8, SNORM), VF(R8G8B8, UINT), VF(R8G8B8, SINT), VF(R16G16B16, SFLOAT), VF(R16G16B16, UNORM), VF(R16G16B16, SNORM), VF(R16G16B16, UINT), VF(R16G16B16, SINT), VF(R32G32B32, SFLOAT), VF(R32G32B32, UINT), VF(R32G32B32, SINT)},
    {VF(R8G8B8A8, UNORM), VF(R8G8B8A8, SNORM), VF(R8G8B8A8, UINT), VF(R8G8B8A8, SINT), VF(R16G16B16A16, SFLOAT), VF(R16G16B16A16, UNORM), VF(R16G16B16A16, SNORM), VF(R16G16B16A16, UINT), VF(R16G16B16A16, SINT), VF(R32G32B32A32, SFLOAT), VF(R32G32B32A32, UINT), VF(R32G32B32A32, SINT)},
};
static const VkFormat VSCALED[4][2][2] = {   // [components][8 / 16 bits][unsigned / signed]
    {{VF(R8, USCALED), VF(R8, SSCALED)}, {VF(R16, USCALED), VF(R16, SSCALED)}}, {{VF(R8G8, USCALED), VF(R8G8, SSCALED)}, {VF(R16G16, USCALED), VF(R16G16, SSCALED)}},
    {{VF(R8G8B8, USCALED), VF(R8G8B8, SSCALED)}, {VF(R16G16B16, USCALED), VF(R16G16B16, SSCALED)}}, {{VF(R8G8B8A8, USCALED), VF(R8G8B8A8, SSCALED)}, {VF(R16G16B16A16, USCALED), VF(R16G16B16A16, SSCALED)}}};
#undef VF
// The Vulkan format for NVN vertex format f whose shader input has class want (DMSH_VK_TYPE_*): the format's own when its class matches, else the same layout in that class
// (Vulkan wants the classes equal). An integer format into a float input keeps its own format and *retype says the input's class must change (DMSH_VK_TYPE_SINT / UINT):
// Maxwell's fetch puts the integer's bits in the register the shader bit-casts, so the vertex module is rewritten to declare that input as an integer vector (vka_spvpatch.c).
// VK_FORMAT_UNDEFINED = not mapped
static VkFormat vin_format(int f, int want, int *changed, int *retype) {
    *changed = 0; *retype = 0;
    int n = 0, col = -1;   // row (components) and column of VROW, or a scaled / packed format
    if (f >= 0x01 && f <= 0x30) { n = (f - 1) / 12 + 1; col = (f - 1) % 12; }
    else if (f >= 0x51 && f <= 0x68) {   // integers read as floats (nvn_mtl.m vconv_i2f): USCALED / SSCALED, none for 32 bits
        int i = (f - 0x51) >> 1, sg = (f - 0x51) & 1, bits = 8 << (i % 3); n = i / 3 + 1;
        if (bits < 32 && want == DMSH_VK_TYPE_FLOAT) return VSCALED[n - 1][bits == 16][sg];
        col = bits == 8 ? 2 + sg : bits == 16 ? 7 + sg : 10 + sg; *changed = want == DMSH_VK_TYPE_FLOAT;
        if (want == DMSH_VK_TYPE_FLOAT) return VROW[n - 1][col];
    } else {
        VkFormat p = f == 0x3D ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : f == 0x69 ? VK_FORMAT_A2B10G10R10_SNORM_PACK32 : f == 0x3F ? VK_FORMAT_B10G11R11_UFLOAT_PACK32 : f == 0x9A ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_UNDEFINED;
        if (p && want != DMSH_VK_TYPE_FLOAT) { *changed = 1; return want == DMSH_VK_TYPE_UINT ? VK_FORMAT_R32_UINT : VK_FORMAT_R32_SINT; }
        return p;
    }
    static const uint8_t cls[12] = {0, 0, 2, 1, 0, 0, 0, 2, 1, 0, 2, 1};   // DMSH_VK_TYPE_* of each column
    if (cls[col] == want) return VROW[n - 1][col];
    if (want == DMSH_VK_TYPE_FLOAT && retype) { *retype = cls[col]; return VROW[n - 1][col]; }
    *changed = 1;
    int bits = col < 4 ? 8 : col < 9 ? 16 : 32, sg = col == 1 || col == 3 || col == 6 || col == 8 || col == 11;
    if (want == DMSH_VK_TYPE_FLOAT) return bits < 32 ? VSCALED[n - 1][bits == 16][sg] : VROW[n - 1][9];
    int base = bits == 8 ? 2 : bits == 16 ? 7 : 10;   // the integer of the same width, in the class asked
    return VROW[n - 1][base + (want == DMSH_VK_TYPE_SINT)];
}
static VkBlendFactor bfac(int f) {
    switch (f) {
    case NVN_BLEND_FUNC_ZERO: return VK_BLEND_FACTOR_ZERO; case NVN_BLEND_FUNC_ONE: return VK_BLEND_FACTOR_ONE;
    case NVN_BLEND_FUNC_SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR; case NVN_BLEND_FUNC_ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case NVN_BLEND_FUNC_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA; case NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case NVN_BLEND_FUNC_DST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA; case NVN_BLEND_FUNC_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case NVN_BLEND_FUNC_DST_COLOR: return VK_BLEND_FACTOR_DST_COLOR; case NVN_BLEND_FUNC_ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case NVN_BLEND_FUNC_SRC_ALPHA_SATURATE: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case NVN_BLEND_FUNC_SRC1_COLOR: return VK_BLEND_FACTOR_SRC1_COLOR; case NVN_BLEND_FUNC_ONE_MINUS_SRC1_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case NVN_BLEND_FUNC_SRC1_ALPHA: return VK_BLEND_FACTOR_SRC1_ALPHA; case NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    case NVN_BLEND_FUNC_CONSTANT_COLOR: return VK_BLEND_FACTOR_CONSTANT_COLOR; case NVN_BLEND_FUNC_ONE_MINUS_CONSTANT_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case NVN_BLEND_FUNC_CONSTANT_ALPHA: return VK_BLEND_FACTOR_CONSTANT_ALPHA; case NVN_BLEND_FUNC_ONE_MINUS_CONSTANT_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    }
    return VK_BLEND_FACTOR_ONE;
}
static VkBlendOp bop(int e) { return e >= 1 && e <= 5 ? (VkBlendOp)(e - 1) : VK_BLEND_OP_ADD; }
static int is_src1(int f) { return f >= NVN_BLEND_FUNC_SRC1_COLOR && f <= NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA; }
static int zero_src1(int f) { return f == NVN_BLEND_FUNC_SRC1_COLOR || f == NVN_BLEND_FUNC_SRC1_ALPHA ? NVN_BLEND_FUNC_ZERO : f == NVN_BLEND_FUNC_ONE_MINUS_SRC1_COLOR || f == NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA ? NVN_BLEND_FUNC_ONE : f; }
// An advanced blend mode as fixed-function factors where one exists (nvn_mtl.m adv_blend: the Porter-Duff modes with uncorrelated overlap)
static blend_st adv_blend(blend_st b) {
    if (!b.adv) return b;
    enum { Z = NVN_BLEND_FUNC_ZERO, O = NVN_BLEND_FUNC_ONE, SA = NVN_BLEND_FUNC_SRC_ALPHA, ISA = NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA, DA = NVN_BLEND_FUNC_DST_ALPHA, IDA = NVN_BLEND_FUNC_ONE_MINUS_DST_ALPHA };
    static const uint8_t pd[][4] = {
        [NVN_BLEND_ADVANCED_MODE_ZERO] = {Z, Z, Z, Z},        [NVN_BLEND_ADVANCED_MODE_SRC] = {O, Z, O, Z},           [NVN_BLEND_ADVANCED_MODE_DST] = {Z, O, Z, O},
        [NVN_BLEND_ADVANCED_MODE_SRC_OVER] = {O, ISA, O, ISA}, [NVN_BLEND_ADVANCED_MODE_DST_OVER] = {IDA, O, IDA, O},
        [NVN_BLEND_ADVANCED_MODE_SRC_IN] = {DA, Z, DA, Z},     [NVN_BLEND_ADVANCED_MODE_DST_IN] = {Z, SA, Z, SA},
        [NVN_BLEND_ADVANCED_MODE_SRC_OUT] = {IDA, Z, IDA, Z},  [NVN_BLEND_ADVANCED_MODE_DST_OUT] = {Z, ISA, Z, ISA},
        [NVN_BLEND_ADVANCED_MODE_SRC_ATOP] = {DA, ISA, Z, O},  [NVN_BLEND_ADVANCED_MODE_DST_ATOP] = {IDA, SA, O, Z},
        [NVN_BLEND_ADVANCED_MODE_XOR] = {IDA, ISA, IDA, ISA},  [NVN_BLEND_ADVANCED_MODE_PLUS] = {O, O, O, O},
        [NVN_BLEND_ADVANCED_MODE_PLUS_CLAMPED] = {O, O, O, O}, [NVN_BLEND_ADVANCED_MODE_PLUS_CLAMPED_ALPHA] = {O, O, O, O},
    };
    const uint8_t *f = b.adv < sizeof pd / sizeof *pd && pd[b.adv][0] ? pd[b.adv] : NULL;
    if (!f || b.adv_ovl || (b.adv_npm && f[0] != O && f[0] != Z)) { VRED_ONCE("advanced blend mode %#x has no fixed-function equivalent: the state's blend functions are used", (unsigned)b.adv); return b; }
    b.src_rgb = b.adv_npm && f[0] == O ? SA : f[0]; b.dst_rgb = f[1]; b.src_a = f[2]; b.dst_a = f[3];
    b.eq_rgb = b.eq_a = NVN_BLEND_EQUATION_ADD;
    return b;
}
// NVN primitive → Vulkan topology; *expand: 1 quads, 2 line loop, 3 quad strip (indices made on the CPU), 0 none; -1 = not drawable
static VkPrimitiveTopology topology(int prim, int *expand) {
    *expand = 0;
    switch (prim) {
    case NVN_DRAW_PRIMITIVE_POINTS: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case NVN_DRAW_PRIMITIVE_LINES: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case NVN_DRAW_PRIMITIVE_LINE_LOOP: *expand = 2; return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case NVN_DRAW_PRIMITIVE_LINE_STRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case NVN_DRAW_PRIMITIVE_TRIANGLES: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case NVN_DRAW_PRIMITIVE_QUAD_STRIP: *expand = 3; return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_FAN: case NVN_DRAW_PRIMITIVE_POLYGON: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    case NVN_DRAW_PRIMITIVE_QUADS: *expand = 1; return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    case NVN_DRAW_PRIMITIVE_LINES_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    case NVN_DRAW_PRIMITIVE_LINE_STRIP_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
    case NVN_DRAW_PRIMITIVE_TRIANGLES_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    case NVN_DRAW_PRIMITIVE_PATCHES: return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
    }
    *expand = -1; return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
}
static VkPrimitiveTopology topo_class(VkPrimitiveTopology t) {   // the pipeline's topology: one of each class, the draw sets its own dynamically
    switch (t) {
    case VK_PRIMITIVE_TOPOLOGY_POINT_LIST: return t;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP: case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case VK_PRIMITIVE_TOPOLOGY_PATCH_LIST: return t;
    default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

// ---------- Guest memory as descriptors ----------
static int cpu_read(uint64_t addr, void *out, size_t n) {   // guest bytes as the CPU sees them now, overlaid with any inline updates deferred in the open pass
    if (!addr) return 0;
    int ok = vka_addr(addr, n, NULL, NULL, NULL) ? (memcpy(out, (const void *)(uintptr_t)addr, n), 1) : !plat_mem_read(addr, out, n);
    if (ok && UB.n) ub_apply(addr, out, n);
    return ok;
}
// PEANUTS begin(upstream-candidate): a uniform word read when the draw's bindings are resolved (vka_walk: a storage buffer's address or a texture handle the shader takes
// from its uniform buffer) is the word as the GPU will see it at the draw: guest RAM with the copies, fills and inline updates recorded before it that the GPU has not done
// (vka_tex_gw_read), then the open pass's deferred updates. cpu_read overlays only the latter, so an update made before a pass break (the 150-draw part split, a target
// change, or every update with DM_VK_UB_DEFER=0) went to the GPU as a copy and the read took the address the memory held before it. Tears of the Kingdom's Depths caves
// (GitHub issue #316) pull each chunk's vertices from a storage buffer at the address in a 0x30-byte record the game writes with nvnCommandBufferUpdateUniformBuffer
// before each draw: a stale address drew another chunk's vertices (stretched slabs, walls gone for a frame). DM_VK_RD_GW=0 (live): the read before this
static int rd_cb(void *ctx, uint64_t addr, void *out, size_t n) {
    (void)ctx;
    if (n && VKA_ENV("DM_VK_RD_GW", 1) && vka_addr(addr, n, NULL, NULL, NULL) && vka_tex_gw_read_placed(addr, n, out)) { if (UB.n) ub_apply(addr, out, n); return 1; }   // (placed memory only: inline updates go nowhere else)
    return cpu_read(addr, out, n);
}
// PEANUTS end
int vka_cpu_read(uint64_t addr, void *out, size_t n) { return cpu_read(addr, out, n); }
// DM_VK_TEX_STATS_TABLE (vka_nanscan.c has the format): the bindless textures a draw reads through a record table of handles in a storage buffer, added to ims / bs / ts
// (m used of cap); returns the new count. Words are read as the CPU sees them now (the records are the CPU's). Every texture is scanned once a frame (the draw's own inputs too)
static const vka_res *res_buf(const vka_res *r, int n, int binding) { for (int i = 0; i < n; i++) if (r[i].what == VKA_R_BUF && r[i].binding == binding) return &r[i]; return NULL; }
// A uniform word of the fragment stage: guest memory (VKA_R_BUF) or a driver segment the host fills (VKA_R_DRV, c0 / c2: the words the shader reads, from vka_drv_fill). The
// table's base is c0's storage buffer table, a driver segment, so a VKA_R_BUF-only read never found it. 1 = read, 0 = binding not there (-1 in *why) or word past its end
static int res_word(const vka_bstate *s, const vka_res *r, int n, int binding, int word, uint32_t *v) {
    for (int i = 0; i < n; i++) {
        if (r[i].binding != binding || word < 0) continue;
        if (r[i].what == VKA_R_BUF) return (!r[i].size || (uint64_t)word * 4 + 4 <= r[i].size) && cpu_read(r[i].addr + (uint64_t)word * 4, v, 4);
        if (r[i].what == VKA_R_DRV) {
            static uint8_t seg[DMSH_DRV_SIZE > DMSH_PUSH_SIZE ? DMSH_DRV_SIZE : DMSH_PUSH_SIZE];
            size_t sz = vka_drv_size(r[i].bank); if ((size_t)word * 4 + 4 > sz) return 0;
            vka_drv_fill(s, 1, r[i].bank, 0, seg); memcpy(v, seg + (size_t)word * 4, 4); return 1;
        }
        return 0;
    }
    return 0;
}
static const char *res_what(const vka_res *r, int n, int binding) {   // for the failure line: what the walk found at that binding
    static const char *nm[] = {"null", "buffer", "c1", "support", "driver segment", "texture", "image", "buffer texture", "gmem map", "gmem log", "shared spill"};
    for (int i = 0; i < n; i++) if (r[i].binding == binding) return r[i].what < sizeof nm / sizeof *nm ? nm[r[i].what] : "other";
    return "absent";
}
static int texstats_table(const vka_bstate *s, uint64_t fs, const vka_res *r, int n, vka_img **ims, int *bs, int *ts, int m, int cap) {
    uint64_t vka_frame(void);
    int k0 = 0;   // the draw's own inputs: each texture once a frame (DM_VK_TEX_STATS_DRAWS > 1 scans several draws that share most of them)
    for (int i = 0; i < m; i++) if (vka_texstats_table_new(ts[i])) { ims[k0] = ims[i]; bs[k0] = bs[i]; ts[k0++] = ts[i]; }
    m = k0;
    char e[160]; if (!vka_env_str("DM_VK_TEX_STATS_TABLE", e, sizeof e) || !*e) return m;
    int sb, bu, bw, au, aw, iu, iw[4], ni = 0, off[4], no = 0; char *q = e, *x;
    sb = (int)strtol(q, &x, 10); if (*x != ',') return m; q = x + 1;
    bu = (int)strtol(q, &x, 10); if (*x != ':') return m; bw = (int)strtol(x + 1, &x, 10); if (*x != ',') return m; q = x + 1;
    au = (int)strtol(q, &x, 10); if (*x != ':') return m; aw = (int)strtol(x + 1, &x, 10); if (*x != ',') return m; q = x + 1;
    iu = (int)strtol(q, &x, 10); if (*x != ':') return m;
    do { iw[ni++] = (int)strtol(x + 1, &x, 10); } while (*x == '/' && ni < 4);
    if (*x != ',') return m;
    do { off[no++] = (int)strtol(x + 1, &x, 10); } while (*x == '/' && no < 4);
    const vka_res *t = res_buf(r, n, sb); uint32_t base = 0, bias = 0;
    int okb = res_word(s, r, n, bu, bw, &base), oka = res_word(s, r, n, au, aw, &bias);
    if (!t || !okb || !oka) {
        if (vka_texstats_room()) VLOG("tex stats table: frame %llu fragment %016llx: not readable: storage binding %d %s (%s), base word %d:%d %s (%s), bias word %d:%d %s (%s)", (unsigned long long)vka_frame(), (unsigned long long)fs,
                                      sb, t ? "ok" : "missing", res_what(r, n, sb), bu, bw, okb ? "ok" : "missing", res_what(r, n, bu), au, aw, oka ? "ok" : "missing", res_what(r, n, au));
        return m;
    }
    for (int k = 0; k < ni; k++) {
        uint32_t v = 0; if (!res_word(s, r, n, iu, iw[k], &v)) continue;
        uint64_t rec = (v & 0xC0000000u) == 0x80000000u ? (uint64_t)(((v & 0xFFFFFu) + bias) << 5) : 0, a = t->addr + (base & 63u) + rec;
        uint32_t w[8] = {0}; int ok = cpu_read(a, w, sizeof w);
        char hb[200] = ""; size_t o = 0;
        for (int j = 0; j < no && o < sizeof hb - 48; j++) {
            uint32_t h = 0; if (ok && off[j] >= 0 && off[j] + 4 <= 32) memcpy(&h, (const uint8_t *)w + off[j], 4);
            int tid = (int)(h & 0xFFFFFu), sid = (int)(h >> 20);
            o += (size_t)snprintf(hb + o, sizeof hb - o, "; +%d: handle %#x (texture ID %d sampler %d)", off[j], h, tid, sid);
            if (!tid || m >= cap || !vka_texstats_table_new(tid)) continue;
            ims[m] = vka_tex_id_img(tid, g_cb); bs[m] = 1000 + 100 * k + off[j]; ts[m++] = tid;
            if (vka_texstats_desc_new(fs, bs[m - 1], tid)) { char why[320]; vka_tex_id_desc(tid, why, sizeof why); vka_img *im = ims[m - 1];
                VLOG("tex stats: fragment %016llx table binding %d texture ID %d sampler %d: %s; image inited %d gpu_owned %d track %d", (unsigned long long)fs, bs[m - 1], tid, sid, why, im ? im->inited : -1, im ? im->gpu_owned : -1, im ? im->track : -1); }
        }
        if (vka_texstats_room())
            VLOG("tex stats table: frame %llu fragment %016llx index %d:%d = %#x (%s), bias %#x, base %#x: record %#llx at %#llx%s: %08x %08x %08x %08x %08x %08x %08x %08x%s", (unsigned long long)vka_frame(), (unsigned long long)fs,
                 iu, iw[k], v, (v & 0xC0000000u) == 0x80000000u ? "a record" : "none: record 0", bias, base, (unsigned long long)rec, (unsigned long long)a, ok ? "" : " (not readable)", w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], hb);
    }
    return m;
}
int vka_mesh_on(void) { return V.mesh && !V.memu; }
// An address in a pool no command has placed yet (lazy placement): placed now, then looked up again, as ubo_desc and ssbo_desc do. The game's own NVN commands place an
// index buffer's or a vertex stream's pool when they name it (hle_nvn.c); the frame replay records those draws without them, and skipped 3,989 of Orbitals' 5,436 draws
// for their index buffers
static int addr_need(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o, const char *why) {
    if (vka_gpu_addr(a, n, b, o)) return 1;   // (an address in a sparse pool binds its physical pages)
    if (!a) return 0;
    mtl_pool_need((const void *)(uintptr_t)a, n ? n : 1, why);
    return vka_gpu_addr(a, n, b, o);
}
// A uniform buffer: bound in place when Vulkan's offset alignment allows (and no inline update is deferred over it in the open pass), else a scratch copy
static int ubo_desc(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *bi) {
    if (!size || size > V.ub_range) size = size ? V.ub_range : 65536 < V.ub_range ? 65536 : V.ub_range;
    VkBuffer b; VkDeviceSize o;
    uint64_t run = vka_addr_run(addr, size, &b, &o);
    // A pool no command has placed yet (lazy placement): placed now, so the shader reads the memory the GPU writes (a copy of the CPU's bytes is stale once GPU work
    // writes it), as ssbo_desc does for a storage buffer
    if (!run && addr) { mtl_pool_need((const void *)(uintptr_t)addr, size, "a uniform buffer"); run = vka_addr_run(addr, size, &b, &o); }
    if (UB.n && ub_overlaps(addr, run ? run : size)) {
        uint64_t sz = run && run < size ? run : size;
        if (UB.m_valid && UB.m_seq == UB.seq && UB.m_addr == addr && UB.m_size == sz) { *bi = (VkDescriptorBufferInfo){UB.m_span.buf, UB.m_span.off, sz}; return 1; }
        vka_span s; if (!vka_scratch(sz, V.ub_align, &s)) return 0;
        if (!vka_tex_gw_read(addr, sz, s.ptr) && !cpu_read(addr, s.ptr, (size_t)sz)) memset(s.ptr, 0, (size_t)sz);
        UB.m_valid = 1; UB.m_seq = UB.seq; UB.m_addr = addr; UB.m_size = sz; UB.m_span = s;
        *bi = (VkDescriptorBufferInfo){s.buf, s.off, sz}; return 1;
    }
    if (run && !(o % V.ub_align) && !(addr % V.ub_align)) { *bi = (VkDescriptorBufferInfo){b, o, run}; return 1; }
    vka_span s; if (!vka_scratch(size, V.ub_align, &s)) return 0;
    if (!cpu_read(addr, s.ptr, size)) { memset(s.ptr, 0, size); VRED_ONCE("uniform buffer at %#llx is not readable: it reads zeros", (unsigned long long)addr); }
    else if (run) VRED_ONCE("uniform buffer at %#llx is not %llu-byte aligned: bound as a copy of the CPU's bytes", (unsigned long long)addr, (unsigned long long)V.ub_align);
    else VRED_ONCE("uniform buffer at %#llx is not in placed guest RAM: bound as a copy of the CPU's bytes", (unsigned long long)addr);
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, size}; return 1;
}
// DM_VK_SB_PEEK=<hex key>[,…] (diagnostic): the storage buffers those shaders may write, as the CPU sees them when the draw or dispatch is recorded and again once its
// submission has completed (vka_draw_peek_commit), to follow sums a shader leaves for the CPU (agl's scene analysis). The first DM_VK_SB_PEEK_LINES (default 200) lines from frame DM_VK_SB_PEEK_FROM (default 0) are logged
typedef struct sb_peek { struct sb_peek *next; uint64_t key, addr, size, frame, fence; int st, binding, flags, n; uint32_t w[64]; } sb_peek;
static sb_peek *g_peek;   // this submission's, handed to the completion at its commit
static _Atomic int g_peek_lines;
static int peek_room(void) {   // counts a line only while below the limit, so a larger DM_VK_SB_PEEK_LINES set later gives room again
    int lim = VKA_ENV("DM_VK_SB_PEEK_LINES", 200), n = atomic_load(&g_peek_lines);
    while (n < lim) if (atomic_compare_exchange_weak(&g_peek_lines, &n, n + 1)) return 1;
    return 0;
}
// DM_VK_SB_PEEK_AT / DM_VK_UB_PEEK_AT=<word>[,<word>…] (live): the first word of each window logged, one line per window (at most 8; default 0)
static int peek_ats(const char *key, int *at) {
    char b[128]; int n = 0;
    if (vka_env_str(key, b, sizeof b)) for (const char *q = b; *q && n < 8;) { char *e; long v = strtol(q, &e, 10); if (e == q) break; at[n++] = v < 0 ? 0 : (int)v; q = *e == ',' ? e + 1 : e; }
    if (!n) at[n++] = 0;
    return n;
}
static void peek_line1(const sb_peek *p, const char *when, uint64_t fence, int at) {
    int nz = 0; for (int i = 0; i < p->n; i++) nz += p->w[i] != 0;
    if (at < 0 || at + 8 > p->n) at = 0;   // the first of the 8 words shown
    const uint32_t *w = p->w + at;
    float f[8] = {0}; memcpy(f, w, sizeof f);
    VLOG("sb peek %s: frame %llu shader %016llx stage %d binding %d flags %#x addr %#llx size %#llx fence %llu: %d of %d words non-zero; words %d-%d %08x %08x %08x %08x %08x %08x %08x %08x (%g %g %g %g %g %g %g %g)", when,
         (unsigned long long)p->frame, (unsigned long long)p->key, p->st, p->binding, p->flags, (unsigned long long)p->addr, (unsigned long long)p->size, (unsigned long long)fence, nz, p->n, at, at + 7,
         w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]);
}
static void peek_line(const sb_peek *p, const char *when, uint64_t fence) {   // one line per DM_VK_SB_PEEK_AT window (the caller counted the first)
    int at[8], n = peek_ats("DM_VK_SB_PEEK_AT", at);
    for (int i = 0; i < n; i++) if (i == 0 || peek_room()) peek_line1(p, when, fence, at[i]); else break;
}
static void peek_done(void *arg) {
    for (sb_peek *p = arg, *nx; p; p = nx) {
        nx = p->next;
        if (cpu_read(p->addr, p->w, (size_t)p->n * 4) && peek_room()) peek_line(p, "done", p->fence);
        free(p);
    }
}
void vka_draw_peek_commit(uint64_t fence) { sb_peek *p = g_peek; g_peek = NULL; for (sb_peek *q = p; q; q = q->next) q->fence = fence; if (p) vka_after(fence, peek_done, p); }
// DM_VK_RANGE_WATCH=<hex addr>[+<hex bytes>] (diagnostic, default 16 bytes, at most 64): who writes those guest bytes, whatever the path (a storage binding, a store through a
// loaded address, a copy, a fill, inline data). In DM_VK_RANGE_WATCH_FRAMES (default 3) frames from DM_VK_RANGE_WATCH_FROM, the GPU copies the range into a slot of its own
// before the submission's first dispatch or transfer (vka_rw_pre) and after each one (vka_rw_point); once the submission is done, every step that changed the bytes is logged with its
// shader key or transfer (`range watch`), then the bytes the CPU reads. Draws are not separated: what a draw writes shows at the next step or the submission's end ('e')
enum { RW_SLOTS = 192, RW_SUBS = 8 };
typedef struct { vka_span s; uint64_t frame, fence; int n, len, busy; uint8_t rec[64]; struct { uint64_t key, a, b; char kind; } ev[RW_SLOTS]; } rw_sub;
static rw_sub g_rws[RW_SUBS], *g_rwc; static _Atomic int g_rw_lines;
static int rw_range(uint64_t *addr, int *len) {
    static uint64_t a; static int n = -1;
    if (n < 0) { const char *q = getenv("DM_VK_RANGE_WATCH"); char *e = NULL; a = q ? strtoull(q, &e, 16) : 0; n = 0;
        if (a) { n = e && *e == '+' ? (int)strtol(e + 1, NULL, 16) : 16; if (n <= 0) n = 16; if (n > 64) n = 64; n = (n + 3) & ~3; } }
    *addr = a; *len = n; return n > 0;
}
static void rw_copy(VkCommandBuffer cb, rw_sub *w, uint64_t addr) {
    VkBuffer b; VkDeviceSize o; if (!vka_addr(addr, (uint64_t)w->len, &b, &o, NULL)) return;
    VkBufferCopy c = {o, w->s.off + (VkDeviceSize)w->n * 64, (VkDeviceSize)w->len}; vk.vkCmdCopyBuffer(cb, b, w->s.buf, 1, &c); vka_barrier(cb);
}
static int rw_on(VkCommandBuffer cb, uint64_t *addr, int *len) {
    uint64_t vka_frame(void);
    if (!cb || !rw_range(addr, len)) return 0;
    uint64_t f = vka_frame(), from = (uint64_t)VKA_ENV("DM_VK_RANGE_WATCH_FROM", 0);
    return f >= from && f < from + (uint64_t)VKA_ENV("DM_VK_RANGE_WATCH_FRAMES", 3);
}
// Before a dispatch or transfer: the submission's first one takes a slot set and copies the bytes before it (slot 0)
void vka_rw_pre(VkCommandBuffer cb) {
    uint64_t addr, vka_frame(void); int len; if (g_rwc || !rw_on(cb, &addr, &len)) return;
    for (int i = 0; i < RW_SUBS && !g_rwc; i++) if (!__atomic_load_n(&g_rws[i].busy, __ATOMIC_ACQUIRE)) g_rwc = &g_rws[i];
    if (!g_rwc) return;   // all in flight: this submission is not followed
    if (!g_rwc->s.ptr && !vka_static((VkDeviceSize)RW_SLOTS * 64, 64, &g_rwc->s)) { g_rwc = NULL; return; }
    g_rwc->busy = 1; g_rwc->n = 0; g_rwc->len = len; g_rwc->frame = vka_frame(); cpu_read(addr, g_rwc->rec, (size_t)len);
    g_rwc->ev[0].kind = 's'; vka_barrier(cb); rw_copy(cb, g_rwc, addr); g_rwc->n = 1;
}
// After a dispatch (kind 'd', key: its shader) or a transfer ('c' copy a -> b, 'f' fill of b, 'u' inline data into b, 't' a texture's bytes written into b) that the replay recorded into cb
void vka_rw_point(VkCommandBuffer cb, char kind, uint64_t key, uint64_t a, uint64_t b) {
    uint64_t addr; int len; if (!g_rwc || !rw_on(cb, &addr, &len) || g_rwc->n >= RW_SLOTS) return;
    g_rwc->ev[g_rwc->n].kind = kind; g_rwc->ev[g_rwc->n].key = key; g_rwc->ev[g_rwc->n].a = a; g_rwc->ev[g_rwc->n].b = b;
    vka_barrier(cb); rw_copy(cb, g_rwc, addr); g_rwc->n++;
}
static void rw_hex(const uint8_t *p, int n, char *o, size_t cap) {
    if (!cap) return;
    size_t pos = 0;
    o[0] = '\0';
    for (int i = 0; i + 4 <= n && pos + 1 < cap; i += 4) {
        uint32_t v;
        memcpy(&v, p + i, 4);
        int wrote = snprintf(o + pos, cap - pos, "%s%08x", i ? " " : "", v);
        if (wrote < 0 || (size_t)wrote >= cap - pos) { o[cap - 1] = '\0'; break; }
        pos += (size_t)wrote;
    }
}
static void rw_done(void *arg) {   // a submission whose bytes no step changed, which the CPU reads as the GPU left them and as it read them when recorded, is not logged
    rw_sub *w = arg; uint64_t addr; int len; rw_range(&addr, &len);
    char h[64 * 9 + 8], h2[64 * 9 + 8], fl[160]; uint8_t now[64];
    int any = 0; for (int i = 1; i < w->n && !any; i++) any = memcmp(w->s.ptr + (size_t)i * 64, w->s.ptr + (size_t)(i - 1) * 64, (size_t)w->len) != 0;
    int rd = cpu_read(addr, now, (size_t)w->len), last = w->n - 1;
    if (!any && rd && !memcmp(now, w->s.ptr + (size_t)last * 64, (size_t)w->len) && !memcmp(now, w->rec, (size_t)w->len)) { __atomic_store_n(&w->busy, 0, __ATOMIC_RELEASE); return; }
    if (atomic_fetch_add(&g_rw_lines, 1) < VKA_ENV("DM_VK_RANGE_WATCH_LINES", 400)) { rw_hex(w->rec, w->len, h, sizeof h); rw_hex(w->s.ptr, w->len, h2, sizeof h2);
        VLOG("range watch: frame %llu fence %llu: %d steps; at recording the CPU read %s, the GPU before the first step %s", (unsigned long long)w->frame, (unsigned long long)w->fence, w->n - 1, h, h2); }
    for (int i = 1; i < w->n; i++) {
        const uint8_t *p = w->s.ptr + (size_t)i * 64, *q = p - 64;
        if (!memcmp(p, q, (size_t)w->len) || atomic_fetch_add(&g_rw_lines, 1) >= VKA_ENV("DM_VK_RANGE_WATCH_LINES", 400)) continue;
        rw_hex(p, w->len, h, sizeof h); fl[0] = 0; for (int j = 0; j < w->len / 4 && j < 8; j++) { float x; memcpy(&x, p + 4 * j, 4); snprintf(fl + strlen(fl), sizeof fl - strlen(fl), "%s%g", j ? " " : "", x); }
        if (w->ev[i].kind == 'd') VLOG("range watch: frame %llu step %d dispatch of %016llx wrote %s (%s)", (unsigned long long)w->frame, i, (unsigned long long)w->ev[i].key, h, fl);
        else if (w->ev[i].kind == 'e') VLOG("range watch: frame %llu step %d the submission's end (draws since the last step) wrote %s (%s)", (unsigned long long)w->frame, i, h, fl);
        else VLOG("range watch: frame %llu step %d %s %#llx -> %#llx wrote %s (%s)", (unsigned long long)w->frame, i, w->ev[i].kind == 'c' ? "copy" : w->ev[i].kind == 'f' ? "fill" : w->ev[i].kind == 'u' ? "inline data" : "texture to buffer",
                  (unsigned long long)w->ev[i].a, (unsigned long long)w->ev[i].b, h, fl);
    }
    if (rd && atomic_fetch_add(&g_rw_lines, 1) < VKA_ENV("DM_VK_RANGE_WATCH_LINES", 400)) { rw_hex(now, w->len, h, sizeof h);
        VLOG("range watch: frame %llu fence %llu done: the CPU reads %s", (unsigned long long)w->frame, (unsigned long long)w->fence, h); }
    __atomic_store_n(&w->busy, 0, __ATOMIC_RELEASE);
}
void vka_rw_commit(uint64_t fence) { rw_sub *w = g_rwc; g_rwc = NULL; if (w) { w->fence = fence; vka_after(fence, rw_done, w); } }
// DM_VK_SB_WATCH=1 with DM_VK_SB_PEEK (diagnostic): the storage buffers the peeked shaders may write are watched, and every other shader's uniform or storage buffer binding
// over one of them is logged once (shader, stage, binding, uniform or storage, its range and whether a uniform buffer is bound in place or as a copy of the CPU's bytes), to
// find who consumes what the peeked shaders leave (agl's scene analysis). Reads through raw global memory or loaded addresses are not seen
static struct { uint64_t key, lo, hi; } g_sbw[64]; static _Atomic int g_nsbw;
static void sb_watch_add(uint64_t key, const vka_res *r) {
    if (!VKA_ENV("DM_VK_SB_WATCH", 0) || !(r->flags & DMSH_VK_BF_RW)) return;
    uint64_t lo = r->addr, hi = r->addr + (r->size ? r->size : 256);
    int n = atomic_load(&g_nsbw); for (int i = 0; i < n; i++) if (g_sbw[i].lo == lo && g_sbw[i].hi == hi) return;
    if (n >= 64) return;
    g_sbw[n].key = key; g_sbw[n].lo = lo; g_sbw[n].hi = hi; atomic_store(&g_nsbw, n + 1);   // (the recording thread only)
    VLOG("sb watch: shader %016llx binding %u writes %#llx-%#llx: watched", (unsigned long long)key, r->binding, (unsigned long long)lo, (unsigned long long)hi);
}
static int tex_peek_new(uint64_t h);
static void sb_watch_use(uint64_t key, int st, const vka_res *r, int storage, const VkDescriptorBufferInfo *bi) {
    int n = atomic_load(&g_nsbw); if (!n) return;
    uint64_t lo = r->addr, hi = r->addr + (r->size ? r->size : 65536);
    for (int i = 0; i < n; i++) {
        if (g_sbw[i].key == key || lo >= g_sbw[i].hi || hi <= g_sbw[i].lo) continue;
        if (!tex_peek_new(~((key * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)r->binding << 48) ^ ((uint64_t)i << 32) ^ ((uint64_t)st << 40) ^ (uint64_t)storage))) continue;
        VkBuffer b; VkDeviceSize o; int inplace = 0;
        if (!storage && bi) inplace = vka_addr_run(r->addr, 1, &b, &o) && bi->buffer == b;
        uint64_t vka_frame(void);
        VLOG("sb watch: frame %llu shader %016llx stage %d binding %u %s %#llx size %#llx flags %#x reads what %016llx writes at %#llx-%#llx", (unsigned long long)vka_frame(), (unsigned long long)key, st, r->binding,
             storage ? "storage" : inplace ? "uniform (in place)" : "uniform (a copy of the CPU's bytes)", (unsigned long long)r->addr, (unsigned long long)r->size, r->flags,
             (unsigned long long)g_sbw[i].key, (unsigned long long)g_sbw[i].lo, (unsigned long long)g_sbw[i].hi);
    }
}
// DM_VK_GMEM_REACH=<MiB> (diagnostic, with DM_VK_SB_PEEK): each 64-bit word of a peeked buffer's first 32 words that lies in a placed segment is taken as a pointer the
// shader loads (raw global memory, the GMEM_MAP table's search), and that pointer and the given MiB after it (a 64 KiB step) are classified as the table finds them: in no
// segment, by the hint of its 2 MiB chunk, by a search of the whole table, or also by a 6-step search (entries 0..63 only: libraries built before e5c087f6, whose
// simplify_helpers cut the search, docs/reference/shaders.md "Global memory at an address loaded from memory"). Logged as `gmem reach`
static void gmem_reach(uint64_t key, const sb_peek *p) {
    static int span = -1; if (span < 0) span = VKA_ENV("DM_VK_GMEM_REACH", 0);
    if (span <= 0) return;
    static uint64_t lo[DMSH_GMEM_MAP_ENTRIES], hi[DMSH_GMEM_MAP_ENTRIES], bda[DMSH_GMEM_MAP_ENTRIES];
    static uint32_t slot[DMSH_GMEM_MAP_ENTRIES];   // the hint each slot holds as gmem_map writes it: chunk << 13 | entry
    int k = vka_mem_chunks(lo, hi, bda, DMSH_GMEM_MAP_ENTRIES - 1);
    if (k <= 0 || k >= DMSH_GMEM_MAP_ENTRIES) return;
    memset(slot, 0, sizeof slot);
    for (int i = 0; i < k; i++) {
        uint64_t sz = 1ull << DMSH_GMEM_HINT_SHIFT, first = (lo[i] + sz - 1) >> DMSH_GMEM_HINT_SHIFT, last = hi[i] >> DMSH_GMEM_HINT_SHIFT;
        for (uint64_t c = first; c < last && c < (1ull << (32 - 13)); c++) slot[c % DMSH_GMEM_MAP_ENTRIES] = (uint32_t)(c << 13 | (unsigned)(i + 1));
    }
    #define SEG(a, out) do { int l_ = 0, h_ = k - 1; out = -1; while (l_ <= h_) { int m_ = (l_ + h_) / 2; if ((a) < lo[m_]) h_ = m_ - 1; else if ((a) >= hi[m_]) l_ = m_ + 1; else { out = m_; break; } } } while (0)
    for (int w = 0; w + 1 < p->n && w < 32; w += 2) {
        uint64_t ptr = (uint64_t)p->w[w] | (uint64_t)p->w[w + 1] << 32; int s0; SEG(ptr, s0);
        if (s0 < 0) continue;
        int none = 0, hint = 0, srch6 = 0, lost = 0, n = 0, maxe = 0;
        for (uint64_t a = ptr; a < ptr + ((uint64_t)span << 20); a += 1u << 16, n++) {
            int s; SEG(a, s);
            if (s < 0) { none++; continue; }
            uint64_t c = a >> DMSH_GMEM_HINT_SHIFT; uint32_t h = slot[c % DMSH_GMEM_MAP_ENTRIES];
            int e = s + 1; if (e > maxe) maxe = e;
            if ((h & 8191) == (uint32_t)e && (h >> 13) == (uint32_t)c && (a >> 32) < 256) hint++;
            else if (e <= 63) srch6++;
            else lost++;
        }
        VLOG("gmem reach: frame %llu shader %016llx binding %d word %d pointer %#llx: table entry %d of %d (segment %#llx-%#llx); its %d MiB in 64 KiB steps: %d in no segment, %d by the hint, %d by a 6-step search, %d only by the whole-table search (entries up to %d)",
             (unsigned long long)p->frame, (unsigned long long)key, p->binding, w, (unsigned long long)ptr, s0 + 1, k, (unsigned long long)lo[s0], (unsigned long long)hi[s0], span, none, hint, srch6, lost, maxe);
    }
    #undef SEG
}
static void sb_peek_note(uint64_t key, int st, const vka_res *r) {
    static uint64_t keys[64]; static int nk = -1;
    if (nk < 0) { nk = 0; for (const char *q = getenv("DM_VK_SB_PEEK"); q && *q && nk < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; keys[nk++] = k; q = *e == ',' ? e + 1 : e; } }
    int hit = 0; for (int i = 0; i < nk && !hit; i++) hit = keys[i] == key;
    if (hit) sb_watch_add(key, r);
    if (!hit || atomic_load(&g_peek_lines) >= VKA_ENV("DM_VK_SB_PEEK_LINES", 200)) return;
    uint64_t vka_frame(void);
    if (vka_frame() < (uint64_t)VKA_ENV("DM_VK_SB_PEEK_FROM", 0)) return;   // not yet: the lines are kept for the frames asked for
    sb_peek *p = calloc(1, sizeof *p); if (!p) return;
    p->key = key; p->addr = r->addr; p->size = r->size; p->frame = vka_frame(); p->st = st; p->binding = (int)r->binding; p->flags = (int)r->flags;
    p->n = r->size && r->size < 256 ? (int)(r->size / 4) : 64;
    if (!cpu_read(p->addr, p->w, (size_t)p->n * 4)) { free(p); return; }
    if (peek_room()) { peek_line(p, "recorded", 0); gmem_reach(key, p); }
    p->next = g_peek; g_peek = p;
}
// DM_VK_UB_PEEK=<hex key>[,…] (diagnostic): the uniform buffers (constant buffers) those shaders' draws and dispatches bind from guest memory, as the CPU sees them when
// recorded: 16 words from word DM_VK_UB_PEEK_AT (default 0) as hex and float, to check a pass's parameters (a tone map's curve, a colour matrix). Shares DM_VK_SB_PEEK_FROM / _LINES
static void ub_peek_note(uint64_t key, int st, const vka_res *r) {
    static uint64_t keys[64]; static int nk = -1;
    if (nk < 0) { nk = 0; for (const char *q = getenv("DM_VK_UB_PEEK"); q && *q && nk < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; keys[nk++] = k; q = *e == ',' ? e + 1 : e; } }
    int hit = 0; for (int i = 0; i < nk && !hit; i++) hit = keys[i] == key;
    uint64_t vka_frame(void);
    if (!hit || vka_frame() < (uint64_t)VKA_ENV("DM_VK_SB_PEEK_FROM", 0) || !peek_room()) return;
    int ats[8], na = peek_ats("DM_VK_UB_PEEK_AT", ats);   // one line per window, each counted
    for (int i = 0; i < na; i++) {
        if (i && !peek_room()) return;
        int at = ats[i];
        uint32_t w[16]; float f[16];
        if (!cpu_read(r->addr + (uint64_t)at * 4, w, sizeof w)) { VLOG("ub peek: frame %llu shader %016llx stage %d binding %u addr %#llx: not readable", (unsigned long long)vka_frame(), (unsigned long long)key, st, r->binding, (unsigned long long)r->addr); return; }
        memcpy(f, w, sizeof f);
        VLOG("ub peek: frame %llu shader %016llx stage %d binding %u addr %#llx size %#llx words %d-%d %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x"
             " (%g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g)", (unsigned long long)vka_frame(), (unsigned long long)key, st, r->binding, (unsigned long long)r->addr, (unsigned long long)r->size, at, at + 15,
             w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15],
             f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11], f[12], f[13], f[14], f[15]);
    }
}
// DM_VK_TEX_PEEK=<hex key>[,…] or `all` (diagnostic): each texture and image binding of those shaders' draws and dispatches (texture ID, what it stands for, its storage and its
// image, the view made or none), and the render targets of every pass that opens (rt_peek), to follow which textures share an image (a cube probe's faces and the lighting
// that samples it). The first DM_VK_TEX_PEEK_LINES (default 400) lines from frame DM_VK_TEX_PEEK_FROM (default 0)
static _Atomic int g_tpeek_lines;
static int tex_peek_on(uint64_t key) {
    static uint64_t keys[64]; static int nk = -1, all;
    if (nk < 0) { int n = 0; const char *q = getenv("DM_VK_TEX_PEEK");
        if (q && !strcmp(q, "all")) all = 1;
        else for (; q && *q && n < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; keys[n++] = k; q = *e == ',' ? e + 1 : e; }
        nk = n; }
    if (!all && !nk) return 0;
    int hit = all || !key; for (int i = 0; i < nk && !hit; i++) hit = keys[i] == key;
    uint64_t vka_frame(void);
    return hit && vka_frame() >= (uint64_t)VKA_ENV("DM_VK_TEX_PEEK_FROM", 0) && atomic_load(&g_tpeek_lines) < VKA_ENV("DM_VK_TEX_PEEK_LINES", 400);
}
static int tex_peek_room(void) { return atomic_fetch_add(&g_tpeek_lines, 1) < VKA_ENV("DM_VK_TEX_PEEK_LINES", 400); }
static int tex_peek_new(uint64_t h) {   // a line not logged yet (each binding, texture ID and outcome, each target and range: once a run)
    static _Atomic uint64_t seen[8192]; h |= 1;
    for (uint32_t i = (uint32_t)(h ^ h >> 29) & 8191, n = 0; n < 8192; i = (i + 1) & 8191, n++) {
        uint64_t o = 0; if (atomic_compare_exchange_strong(&seen[i], &o, h)) return 1;
        if (o == h) return 0;
    }
    return 0;
}
static void tex_peek(uint64_t key, int st, const vka_res *r, VkImageView v, int storage) {
    if (!tex_peek_on(key) || !tex_peek_new((key * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)r->binding << 48) ^ ((uint64_t)(uint32_t)r->tid << 8) ^ (uint64_t)(v != 0) ^ ((uint64_t)st << 40)) || !tex_peek_room()) return;
    char why[400]; vka_tex_id_peek(r->tid, why, sizeof why);
    uint64_t vka_frame(void);
    VLOG("tex peek: frame %llu shader %016llx stage %d binding %u shape %#x%s texture ID %d sampler ID %d view %s: %s", (unsigned long long)vka_frame(), (unsigned long long)key, st, r->binding, r->dim,
         storage ? " (storage)" : "", r->tid, r->sid, v ? "made" : "none", why);
}
static void rt_peek(const char *what, int i, const tex_t *t, const vka_img *im, uint32_t lv, uint32_t l0, uint32_t nl) {
    if (!tex_peek_on(0) || !tex_peek_new((t->serial * 0xC2B2AE3D27D4EB4Full) ^ ((uint64_t)lv << 56) ^ ((uint64_t)l0 << 40) ^ ((uint64_t)nl << 24) ^ (uint64_t)(uint8_t)what[0]) || !tex_peek_room()) return;
    uint64_t vka_frame(void);
    VLOG("rt peek: frame %llu %s %d: serial %llu target %d format %#x %ux%ux%u levels %u mem %p; drawn level %u layers %u+%u; image serial %llu mem %p %ux%u layers %u levels %u", (unsigned long long)vka_frame(), what, i,
         (unsigned long long)t->serial, t->d.target, t->d.format, t->d.width, t->d.height, t->d.depth, t->d.levels, (void *)t->mem, lv, l0, nl,
         im ? (unsigned long long)im->serial : 0ULL, im ? (const void *)im->mem : NULL, im ? im->w : 0, im ? im->h : 0, im ? im->layers : 0, im ? im->levels : 0);
}
static int ssbo_desc(uint64_t addr, uint64_t size, VkDescriptorBufferInfo *bi) {
    VkBuffer b; VkDeviceSize o;
    uint64_t run = vka_gpu_addr_run(addr, size ? size : V.sb_range, &b, &o);   // (an address in a sparse pool binds its physical pages)
    // No NVN command named this address (a storage buffer address read from a uniform buffer word, DMSH_VK_KIND_SBUF_UBO), so nothing placed its pool: placed now, as a
    // command naming it would have (Orbitals keeps per-primitive data in a shader-code pool that only such words reach; unbound, its walls and floors were not drawn)
    if (!run && addr) { mtl_pool_need((const void *)(uintptr_t)addr, size ? size : 1, "a storage buffer address read from a uniform buffer"); run = vka_gpu_addr_run(addr, size ? size : V.sb_range, &b, &o); }
    if (!run) { VRED_ONCE("storage buffer at %#llx is not in placed guest RAM: it is not bound", (unsigned long long)addr); return 0; }
    if (run > V.sb_range) run = V.sb_range;
    *bi = (VkDescriptorBufferInfo){b, o, run}; return 1;
}
// Driver segments (c0, c2, the push bank) and raw global memory's table, kept from the last draw of this submission that filled them: a draw whose segment holds the same
// bytes binds the same scratch span (DM_VK_DRV_MEMO, live, default 1). Each draw used to fill a fresh 2.5 KB span per segment it reads (memset and fill into scratch, under
// the scratch lock: ~10 KB of writes a draw, ~80 MB a frame in DKB's level), so no two draws' pushes were ever the same and the push dedupe (push_same) never matched them.
// Graphics stages only: an indirect dispatch's counts are copied into its c0 by the GPU (vka_dispatch). A span lives until the submission's fence (vka_scratch_retire at
// its commit), so the memo is forgotten at each submission's start (vka_draw_sub_begin)
typedef struct { VkBuffer buf; VkDeviceSize off; vka_span first_store_support; } c0_at;
static struct { int valid; vka_span s; uint64_t k[3]; uint8_t b[DMSH_DRV_SIZE]; } g_dm[VKA_NSTAGE][3];   // k: what the bytes were filled from (drv_key)
static struct { int valid; uint64_t gen; vka_span s; } g_gm;
static struct { int valid; uint32_t ref; vka_span s; } g_sm_ref;   // the support buffer with the alpha test's reference (stage_writes)
static struct { int valid; vka_span s; uint32_t v[VKA_TB_SKIP_BYTES / 4]; } g_tbs[VKA_NSTAGE];   // the elements a stage's texel buffer views start early by, as last bound (tb_skips)
static int g_drv_memo = 1, g_drv_stamp = 1; static uint64_t g_dm_hit, g_dm_miss, g_dm_stamp;
static void drv_memo_reset(void) { for (int st = 0; st < VKA_NSTAGE; st++) for (int b = 0; b < 3; b++) g_dm[st][b].valid = 0; for (int st = 0; st < VKA_NSTAGE; st++) g_tbs[st].valid = 0; g_gm.valid = 0; g_sm_ref.valid = 0; g_drv_memo = VKA_ENV("DM_VK_DRV_MEMO", 1); g_drv_stamp = VKA_ENV("DM_VK_DRV_STAMP", 1); }
// What a graphics stage's segment is filled from (vka_bind.c vka_drv_fill), as stamps and values: c0 from the stage's storage buffers, the base instance and the sample
// count; c2 from the stage's texture, sampler and image handles (and the pools' bases when the shader reads the pools); the push bank from the pushed constants. The same
// key as the memo's: the same bytes, so the draw binds the memo's span without filling the segment and comparing it (DM_VK_DRV_STAMP, live from the next submission,
// default 1; 0: filled and compared every draw, as before). A c2 fill and compare is ~0.3 us a stage on the Mac (its 2.5 KB, 300 handle words)
static void drv_key(const vka_dstate *d, int st, int bi_, int pool, uint64_t k[3]) {
    if (bi_ == 0) { k[0] = d->s_ssbo[st]; k[1] = d->b.base_instance; k[2] = d->b.samples; }
    else if (bi_ == 1) { k[0] = d->s_tex[st]; k[1] = pool ? (uint64_t)(uint32_t)d->b.tex_base | (uint64_t)(uint32_t)d->b.samp_base << 32 : 0; k[2] = (uint64_t)(pool != 0); }
    else { k[0] = d->s_push; k[1] = k[2] = 0; }
}
static int drv_seg(const vka_dstate *d, int st, int bank, int pool, VkDescriptorBufferInfo *bi, c0_at *c0) {
    size_t sz = vka_drv_size(bank); vka_span s;
    // One memo slot per segment kind: c0, c2 and the push bank. Any other driver bank (an all-zero c17-style read of DMSH_DRV_SIZE bytes) takes the fill below: sharing
    // the push bank's slot, an all-zero push block matched it and the 0x100-byte span was bound with a 0xA00-byte range (other draws' scratch, or past the buffer)
    int bi_ = bank == 0 ? 0 : bank == 2 ? 1 : bank == DMSH_PUSH_BANK ? 2 : -1;
    if (g_drv_memo && bi_ >= 0 && st != 5 && sz <= DMSH_DRV_SIZE) {
        static uint8_t tmp[DMSH_DRV_SIZE];
        typeof(g_dm[0][0]) *m = &g_dm[st][bi_];
        uint64_t key[3]; drv_key(d, st, bi_, pool, key);
        if (g_drv_stamp && m->valid && !memcmp(m->k, key, sizeof key)) { g_dm_hit++; g_dm_stamp++; *bi = (VkDescriptorBufferInfo){m->s.buf, m->s.off, sz}; return 1; }
        vka_drv_fill(&d->b, st, bank, pool, tmp);
        if (m->valid && !memcmp(m->b, tmp, sz)) { memcpy(m->k, key, sizeof key); g_dm_hit++; *bi = (VkDescriptorBufferInfo){m->s.buf, m->s.off, sz}; return 1; }
        if (!vka_scratch(sz, V.ub_align, &s)) return 0;
        memcpy(s.ptr, tmp, sz); memcpy(m->b, tmp, sz); memcpy(m->k, key, sizeof key); m->s = s; m->valid = 1; g_dm_miss++;
        *bi = (VkDescriptorBufferInfo){s.buf, s.off, sz};
        return 1;
    }
    if (!vka_scratch(sz, V.ub_align, &s)) return 0;
    vka_drv_fill(&d->b, st, bank, pool, s.ptr);
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, sz};
    if (bank == 0 && c0) { c0->buf = s.buf; c0->off = s.off; }
    return 1;
}
// The block of the elements a shader's texel buffer views start early by (vka_spvpatch.c vka_spv_tbuf_skip), v by binding % 64: the zero span when every view starts at its
// buffer's first element, the last draw's span when its counts are the same
static int tb_skips(int st, const uint32_t v[VKA_TB_SKIP_BYTES / 4], VkDescriptorBufferInfo *bi) {
    uint32_t any = 0; for (int i = 0; i < VKA_TB_SKIP_BYTES / 4; i++) any |= v[i];
    if (!any) { *bi = (VkDescriptorBufferInfo){g_zero.buf, g_zero.off, VKA_TB_SKIP_BYTES}; return 1; }
    if (!g_drv_memo || !g_tbs[st].valid || memcmp(g_tbs[st].v, v, VKA_TB_SKIP_BYTES)) {
        g_tbs[st].valid = 0;
        if (!vka_scratch(VKA_TB_SKIP_BYTES, V.ub_align, &g_tbs[st].s)) return 0;
        memcpy(g_tbs[st].s.ptr, v, VKA_TB_SKIP_BYTES); memcpy(g_tbs[st].v, v, VKA_TB_SKIP_BYTES); g_tbs[st].valid = 1;
    }
    *bi = (VkDescriptorBufferInfo){g_tbs[st].s.buf, g_tbs[st].s.off, VKA_TB_SKIP_BYTES}; return 1;
}
// Raw global memory's table (dmsh_abi.h DMSH_GMEM_MAP_*): entry 0 empty (its last 8 bytes: the sink, vka_mem_sink), then the placed chunks by address with delta = device address - guest address, unused entries at ~0,
// and the chunks' lookup hints in word 6 (vka_gmem.h)
// (kept while no segment comes or goes: vka_mem_gen, and DM_VK_DRV_MEMO)
uint64_t vka_mem_gen(void);
static int gmem_map(VkDescriptorBufferInfo *bi) {
    size_t n = (size_t)DMSH_GMEM_MAP_ENTRIES * DMSH_GMEM_MAP_ENTRY;
    uint64_t gen = vka_mem_gen();
    if (g_drv_memo && g_gm.valid && g_gm.gen == gen) { *bi = (VkDescriptorBufferInfo){g_gm.s.buf, g_gm.s.off, n}; return 1; }
    vka_span s; if (!vka_scratch(n, V.sb_align, &s)) return 0;
    memset(s.ptr, 0xff, n); memset(s.ptr, 0, DMSH_GMEM_MAP_ENTRY);
    { uint64_t sink = vka_mem_sink(); memcpy(s.ptr + 24, &sink, 8); }   // entry 0's last words: where an access in no pool goes (vk_android_spv.py gmem_sink)
    static uint64_t lo[DMSH_GMEM_MAP_ENTRIES], hi[DMSH_GMEM_MAP_ENTRIES], bda[DMSH_GMEM_MAP_ENTRIES];
    int k = vka_mem_chunks(lo, hi, bda, DMSH_GMEM_MAP_ENTRIES - 1);
    for (int i = 0; i < k && i + 1 < DMSH_GMEM_MAP_ENTRIES; i++) {   // word 7: the span a raw load's check of its last entry reads (vka_gmem.h)
        uint64_t e[4] = {lo[i], hi[i], bda[i] - lo[i], (uint64_t)vka_gmem_span(lo[i], hi[i]) << 32};
        memcpy(s.ptr + (size_t)(i + 1) * DMSH_GMEM_MAP_ENTRY, e, sizeof e);
    }
    vka_gmem_hints(s.ptr, lo, hi, k);   // the 2 MiB chunks' lookup hints, none at entry 0 (the sink's words: vka_gmem.h)
    g_gm.valid = 1; g_gm.gen = gen; g_gm.s = s;   // (a segment that came between the read of gen and the table: the next draw sees a new gen and builds it again)
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, n}; return 1;
}
// A compute program's shared memory past the device's limit (DMSH_VK_KIND_SHARED_SPILL; Ryujinx StructuredIr/SharedSpillInfo.cs): one buffer for the process
// (DM_VK_SHARED_SPILL_MB, default 16 MiB, at least one slice), reused by every such dispatch: each dispatch ends with a barrier (vka_dispatch), so the next one finds it free.
// A dispatch binds slices for as many workgroups as it has, or as the buffer holds; workgroup w takes slice w mod the slices bound. A dispatch with more workgroups than
// that runs in parts (vkCmdDispatchBase, a barrier between them), each part's linear indices a contiguous run no longer than the slices, so no two workgroups that may run
// at once share a slice. An indirect dispatch's group count is known only on the GPU: it gets the whole buffer (open: correct while no two workgroups the buffer's slice
// count apart run at once, which in-order workgroup launch makes very likely but Vulkan does not promise)
static vka_span g_spill; static VkDeviceSize g_spill_cap, g_spill_range;
static uint32_t spill_bytes(const vka_shader *cs) {
    for (unsigned i = 0; i < cs->e->bind_count; i++) if (cs->b[i].kind == DMSH_VK_KIND_SHARED_SPILL) return cs->b[i].bytes;
    return 0;
}
static int spill_buf(uint32_t slice) {
    static int failed;
    if (!g_spill.buf && !failed) {   // made once, at the first such dispatch (one try: a failure is logged once and their dispatches are skipped)
        VkDeviceSize cap = (VkDeviceSize)VKA_ENV("DM_VK_SHARED_SPILL_MB", 16) << 20, lim = V.props.limits.maxStorageBufferRange;
        if (lim && cap > lim) cap = lim;
        if (cap < (VkDeviceSize)DMSH_VK_SHARED_MAX * 2) cap = (VkDeviceSize)DMSH_VK_SHARED_MAX * 2;   // at least one slice of any program the build moves (they declare under twice the limit)
        if ((lim && cap > lim) || !vka_static(cap, V.sb_align, &g_spill)) { failed = 1; g_spill.buf = VK_NULL_HANDLE; VRED("no shared memory spill buffer of %llu bytes", (unsigned long long)cap); return 0; }
        g_spill_cap = cap;
        VLOG("shared memory spill buffer: %llu KiB (%llu slices of the first program's %u bytes)", (unsigned long long)(cap >> 10), (unsigned long long)(cap / slice), slice);
    }
    return g_spill.buf && g_spill_cap >= slice;
}
static void spill_dispatch(uint32_t x, uint32_t y, uint32_t z, uint64_t ns) {
    int first = 1;
    #define PART(bx, by, bz, cx, cy, cz) do { if (!first) vka_barrier(g_cb); first = 0; vk.vkCmdDispatchBase(g_cb, bx, by, bz, cx, cy, cz); } while (0)
    #define MIN(a, b) ((a) < (b) ? (a) : (b))
    if ((uint64_t)x * y <= ns) { uint32_t c = (uint32_t)(ns / ((uint64_t)x * y)); for (uint32_t z0 = 0; z0 < z; z0 += c) PART(0, 0, z0, x, y, MIN(c, z - z0)); }
    else if (x <= ns) { uint32_t c = (uint32_t)(ns / x); for (uint32_t zz = 0; zz < z; zz++) for (uint32_t y0 = 0; y0 < y; y0 += c) PART(0, y0, zz, x, MIN(c, y - y0), 1); }
    else for (uint32_t zz = 0; zz < z; zz++) for (uint32_t yy = 0; yy < y; yy++) for (uint32_t x0 = 0; x0 < x; x0 += (uint32_t)ns) PART(x0, yy, zz, MIN((uint32_t)ns, x - x0), 1, 1);
    #undef PART
    #undef MIN
}
// A repaired layer stage can write a bitmap while the prepared library still uses page hashes.
static int gmem_log(VkDescriptorBufferInfo *bi, unsigned differs) {
    if (vka_tex_gml_take(bi, differs)) return 1;   // read when the submission is done: the textures over the pages its stores wrote are uploaded again
    size_t n = vka_gml_bytes(differs);   // (none free: a cleared one nobody reads, of the shader's format, vka_gml.h)
    vka_span s; if (!vka_scratch(n, V.sb_align, &s)) return 0;
    memset(s.ptr, 0, n);
    *bi = (VkDescriptorBufferInfo){s.buf, s.off, n}; return 1;
}

int vka_rt_memory(VkDescriptorBufferInfo *map, VkDescriptorBufferInfo *log) {
    return gmem_map(map) && gmem_log(log, vka_shader_lib_differs());
}

// Unbound images on devices without null descriptors use zero views of the requested type.
VkImageView placeholder(uint8_t dim, int storage) {
    static vka_img *images[3][3]; static VkImageView cache[3][7][3];   // shape and numeric class each own their image
    int cls = dim & DMSH_VK_DIM_SINT ? 1 : dim & DMSH_VK_DIM_UINT ? 2 : 0, d = dim & DMSH_VK_DIM_MASK, a = (dim & DMSH_VK_DIM_ARRAY) != 0;
    if ((dim & DMSH_VK_DIM_MS) || d == 0) return VK_NULL_HANDLE;   // 1D shapes: the replay makes no 1D images (vka_tex.c img_create) and the translator declares none
    VkImageViewType vt = d == 0 ? (a ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D) : d == 2 ? VK_IMAGE_VIEW_TYPE_3D : d == 3 ? (a ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE) : a ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    if (cache[storage][vt][cls]) return cache[storage][vt][cls];
    // An integer placeholder has an integer image from its first use. A shared RGBA8 image has only its UNORM / sRGB formats in its format list:
    // SINT / UINT views of it fell back to UNORM ("which its format list does not have: viewed in its own format"). Unbound descriptors read a typed
    // zero without learning formats (rendering.md, Integer unbound-image placeholders using normalized views)
    int shape = d == 2 ? 1 : d == 0 ? 2 : 0;
    vka_img **pim = &images[shape][cls];
    if (!*pim) {   // a texture of our own, made through the same path as the game's (zeroed at first use)
        static const int formats[3] = {NVN_FORMAT_RGBA8, NVN_FORMAT_RGBA8I, NVN_FORMAT_RGBA8UI};
        static tex_t t[3][3]; tex_t *tt = &t[shape][cls]; memset(tt, 0, sizeof *tt);
        tt->d.target = d == 2 ? NVN_TEXTURE_TARGET_3D : d == 0 ? NVN_TEXTURE_TARGET_1D_ARRAY : NVN_TEXTURE_TARGET_CUBEMAP_ARRAY; tt->d.format = formats[cls];
        tt->d.width = 1; tt->d.height = 1; tt->d.depth = d == 2 ? 1 : 6; tt->d.levels = 1; tt->d.flags = NVN_TEXTURE_FLAGS_IMAGE; tt->d.gob_order = vka_gob_order();
        nvn_tex_layout(&tt->d, &tt->L); tt->serial = nvn_new_serial();
        // Cache hits never touch the texture's age. Hold each backing image for
        // the lifetime of these static views so pruning cannot destroy them.
        *pim = vka_tex_ref(vka_tex_get(tt, g_cb));
        if (!*pim) return VK_NULL_HANDLE;
    }
    static const VkFormat f[3] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SINT, VK_FORMAT_R8G8B8A8_UINT};
    uint32_t na = vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY ? 6 : vt == VK_IMAGE_VIEW_TYPE_2D_ARRAY || vt == VK_IMAGE_VIEW_TYPE_1D_ARRAY ? (*pim)->layers : 1;
    return cache[storage][vt][cls] = vka_view(*pim, f[cls], vt, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, na, NULL);
}

// Where a draw's CPU time goes: the virtual counter at each phase boundary of vka_draw, in the draws timed (every draw with DM_VK_PROF=1, logged with the replay statistics;
// else one in DM_VK_PACE_PROF for the pace line). Cumulative; each reader keeps its own last reading. g_pt_n: draws timed, g_pt_tot: their whole time
static uint64_t g_pt_last, g_pt[9], g_ps[6], g_pt_n, g_pt_tot; static int g_pt_ph;
static inline uint64_t cntvct(void) { uint64_t v; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v)); return v; }
// Only one replay worker records these draws. Keep the pace profiler's
// independent sampling cadence and read the counter once for both consumers.
static vka_record_cost *g_cost;
static inline void record_stage(unsigned stage, uint64_t begin) {
    if (!begin) return;
    uint64_t ticks = cntvct() - begin;
    if (g_prof) g_ps[stage] += ticks;
    if (g_cost) {
        if (stage == 0) g_cost->walk += ticks;
        else if (stage == 1) g_cost->writes += ticks;
        else g_cost->sets += ticks;
    }
}
// ---------- Set 0 from the walk ----------
typedef struct { VkWriteDescriptorSet w[VKAP_MAX]; VkDescriptorBufferInfo bi[VKAP_MAX]; VkDescriptorImageInfo ii[VKAP_MAX]; VkBufferView bv[VKAP_MAX]; uint64_t ad[VKAP_MAX]; uint8_t dim[VKAP_MAX]; uint32_t n; } writes_t;   // ad: a guest buffer's address (0 = other); dim: the shape the shader declares (set_no_nulls)
// Vulkan state caches must distinguish signed zero and preserve NaN payloads. Compare the
// encoded words of the packed state, without converting them to floating point values.
static int state_bits_equal(const void *a, const void *b, size_t bytes) {
    return memcmp(a, b, bytes) == 0;
}
static writes_t g_w;
// A texture or image read by a shader that declares it in another numeric class (float / uint / sint) than the view the game binds: logged once per shader, stage and binding
// (the first 64), with the texture. Such a binding is read through a view of the shader's class of the same texel size (vka_tex.c class_twin) unless its module is retyped.
// Only mismatches are kept (seen, at most 64), so a lookup walks no more than the ones logged, and nothing is looked up once 64 are logged. The texture's class comes from
// vka_tex_id_class_rec's cache. The table used to take every key, matching ones too: MKW logs no mismatch, so it filled, and every key not in it then walked all 4096
// slots on each texture binding of each draw, a quarter of the replay thread's CPU on the Thor (simpleperf, race 1, 2 Dec 2026: 30 % of the samples in libnxhost on
// vk-replay, at this loop)
static void class_note(const vka_shader *sh, int st, const vka_res *r, int tid, int storage) {
    static uint64_t seen[64]; static int nlog;
    if (nlog >= 64) return;
    int want = r->dim & DMSH_VK_DIM_SINT ? 2 : r->dim & DMSH_VK_DIM_UINT ? 1 : 0;
    int have = vka_tex_id_class_rec(tid);
    if (have == want) return;
    uint64_t h = sh->key ^ (uint64_t)st << 56 ^ (uint64_t)r->binding << 40 ^ (uint64_t)want << 38;
    for (int i = 0; i < nlog; i++) if (seen[i] == h) return;
    seen[nlog++] = h;
    static const char *cn[3] = {"float", "uint", "sint"}; char why[320]; vka_tex_id_desc(tid, why, sizeof why);
    VLOG("class: shader %016llx stage %d binding %u declares a %s %s, texture ID %d is %s (%s)", (unsigned long long)sh->key, st, r->binding, cn[want], storage ? "image" : "texture", tid, cn[have], why);
}
static vka_res g_res[512];   // the NaN scan's own walk (DM_VK_NANSCAN_FS)
static VkViewport draw_viewport(const vka_dstate *d) {
    // Viewport and scissor. The translator writes clip space for Metal (y up, origin upper left): Metal's viewport, flipped for a lower-left window origin as on Metal, then given
    // a negative height, maps it as Metal does (android/SHADERS.md "Depth and Y")
    float vx = d->has_vp ? d->vp[0][0] : 0, vy = d->has_vp ? d->vp[0][1] : 0, vw = d->has_vp ? d->vp[0][2] : (float)R.full_w, vh = d->has_vp ? d->vp[0][3] : (float)R.full_h;
    // The window origin is the one the viewport was recorded with (p_viewports.origin), not the device's now: the replay runs behind the game's thread, which may have
    // switched it since. A capture from before the origin was recorded, and the implicit full-target viewport, take the device's
    if (d->has_vp && d->vp_origin[0] ? d->vp_origin[0] == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT + 1 : vka_origin_ll()) { vy += vh; vh = -vh; }
    { uint32_t sw; memcpy(&sw, d->vp_sw[0], 4);
      if (sw == 0x100) { vy += vh; vh = -vh; }
      else if (sw) VRED_ONCE("viewport swizzle %d,%d,%d,%d not implemented (drawn unswizzled)", d->vp_sw[0][0], d->vp_sw[0][1] ^ 2, d->vp_sw[0][2] ^ 4, d->vp_sw[0][3] ^ 6); }
    float n0 = d->dr[0] < 0 ? 0 : d->dr[0] > 1 ? 1 : d->dr[0], n1 = d->dr[1] < 0 ? 0 : d->dr[1] > 1 ? 1 : d->dr[1];
    if (!vw) vw = 1; if (!vh) vh = 1;
    return (VkViewport){vx, vy + vh, vw, -vh, n0, n1};
}

// One stage's results as descriptor writes. 0 = the draw cannot run (logged)
static int stage_writes(const vka_dstate *d, int st, const vka_shader *sh, const vka_res *r, int n, int pool, c0_at *c0, int depth_copy) {
    uint32_t skip[VKA_TB_SKIP_BYTES / 4]; if (sh->tb_mask) memset(skip, 0, sizeof skip);
    for (int i = 0; i < n; i++) {
        if (g_w.n == VKAP_MAX) { VRED_ONCE("more than %d descriptors in one draw", VKAP_MAX); return 0; }
        uint32_t k = g_w.n;
        VkWriteDescriptorSet *w = &g_w.w[k]; VkDescriptorBufferInfo *bi = &g_w.bi[k]; VkDescriptorImageInfo *ii = &g_w.ii[k];
        g_w.ad[k] = r[i].what == VKA_R_BUF ? r[i].addr : 0; g_w.dim[k] = r[i].dim;
        *w = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = r[i].binding, .dstArrayElement = r[i].elem, .descriptorCount = 1, .descriptorType = (VkDescriptorType)r[i].desc};
        int ok = 1;
        switch (r[i].desc) {
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: {
            int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            switch (r[i].what) {
            case VKA_R_BUF: ok = storage ? ssbo_desc(r[i].addr, r[i].size, bi) : ubo_desc(r[i].addr, r[i].size, bi);
                if (ok && storage && (r[i].flags & DMSH_VK_BF_RW)) vka_tex_gw_opaque(r[i].addr, bi->range);   // the shader may store into it
                if (ok && storage) sb_peek_note(sh->key, st, &r[i]);
                if (ok && st == 5 && pool && r[i].kind == DMSH_VK_KIND_CBUF && r[i].binding < 64 && (sh->handle_tables >> r[i].binding & 1)) {
                    // A dispatch can bake a texture once at scene load. The GPU feedback for
                    // its pool reads arrives too late to supply the inputs to that dispatch.
                    static uint64_t handles[8192];   // recording thread, like g_wk
                    size_t bytes = r[i].size < sizeof handles ? (size_t)r[i].size : sizeof handles;
                    if (bytes && rd_cb(NULL, r[i].addr, handles, bytes)) vka_tex_handle_table(handles, bytes / 8, g_cb);
                }
                if (ok && !storage) ub_peek_note(sh->key, st, &r[i]);
                if (ok) sb_watch_use(sh->key, st, &r[i], storage, bi);
                break;
            case VKA_R_C1: if (sh->c1_len) *bi = (VkDescriptorBufferInfo){sh->c1.buf, sh->c1.off, (sh->c1_len + 15) & ~(VkDeviceSize)15}; else ok = 0; break;
            case VKA_R_SUPPORT:
                if (depth_copy) {
                    VkViewport vp = draw_viewport(d);
                    // the rectangle, then the downsampling vertex shader's own offset in source texels (depth_copy.frag; vk_depth_copy's `down`)
                    float nudge = DM_GAME_DEPTH_COPY_DOWN ? -0.01f : 0.0f, rect[8] = {vp.x, vp.y + vp.height, vp.width, -vp.height, nudge, nudge, 0, 0};
                    vka_span s;
                    if (!vka_scratch(VKA_SUPPORT_SIZE, V.ub_align, &s)) return 0;
                    memcpy(s.ptr, g_support.ptr, VKA_SUPPORT_SIZE);
                    memcpy(s.ptr, rect, sizeof rect);
                    *bi = (VkDescriptorBufferInfo){s.buf, s.off, VKA_SUPPORT_SIZE};
                } else if (st == 1 && (sh->e->flags & DMSH_VK_F_ALPHA_TEST) && d->color.alpha_func && d->color.alpha_func != NVN_ALPHA_FUNC_ALWAYS) {   // word 0: the alpha test's reference
                    vka_span s;
                    if (g_drv_memo && g_sm_ref.valid && state_bits_equal(&g_sm_ref.ref, &d->alpha_ref, sizeof d->alpha_ref)) s = g_sm_ref.s;   // the same reference as the last alpha-tested draw: its copy (DM_VK_DRV_MEMO)
                    else { if (!vka_scratch(VKA_SUPPORT_SIZE, V.ub_align, &s)) return 0;
                           memcpy(s.ptr, g_support.ptr, VKA_SUPPORT_SIZE); memcpy(s.ptr, &d->alpha_ref, 4);
                           g_sm_ref.valid = 1; memcpy(&g_sm_ref.ref, &d->alpha_ref, 4); g_sm_ref.s = s; }
                    *bi = (VkDescriptorBufferInfo){s.buf, s.off, VKA_SUPPORT_SIZE};
                } else if (st == 5 && c0 && c0->first_store_support.buf) {
                    const vka_span *support = &c0->first_store_support;
                    *bi = (VkDescriptorBufferInfo){support->buf, support->off, VKA_SUPPORT_SIZE};
                } else *bi = (VkDescriptorBufferInfo){g_support.buf, g_support.off, VKA_SUPPORT_SIZE};
                break;
            case VKA_R_DRV: { uint64_t td_ = (g_prof || g_cost) ? cntvct() : 0;
                if (!drv_seg(d, st, r[i].bank, pool, bi, c0)) return 0;
                if (g_prof || g_cost) {
                    uint64_t dt = cntvct() - td_;
                    if (g_prof) g_ps[3] += dt;
                    if (g_cost) { g_cost->drv_write += dt; g_cost->drv_count++; }
                }
                break; }
            case VKA_R_GMEM_MAP: ok = gmem_map(bi); break;
            case VKA_R_GMEM_LOG: ok = gmem_log(bi, sh->lib->differs); break;
            case VKA_R_SHARED_SPILL: ok = st == 5 && g_spill_range && g_spill.buf; if (ok) *bi = (VkDescriptorBufferInfo){g_spill.buf, g_spill.off, g_spill_range}; break;
            default: ok = 0; break;
            }
            if (!ok) { if (V.null_desc) *bi = (VkDescriptorBufferInfo){VK_NULL_HANDLE, 0, VK_WHOLE_SIZE}; else *bi = (VkDescriptorBufferInfo){storage ? g_sink.buf : g_zero.buf, storage ? g_sink.off : g_zero.off, 65536}; }
            w->pBufferInfo = bi;
            break; }
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: case VK_DESCRIPTOR_TYPE_SAMPLER: case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: {
            int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; uint64_t ti_ = g_prof ? cntvct() : 0;
            int nearest = 0; VkImageView v = VK_NULL_HANDLE; VkSampler s = VK_NULL_HANDLE; VkImageLayout lay = VK_IMAGE_LAYOUT_GENERAL;
            if (r[i].desc != VK_DESCRIPTOR_TYPE_SAMPLER) {
                int tid = r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG ? r[i].tid : 0;
                if (tid && vka_tex_id_is_buffer(tid)) {   // a buffer texture read as an image: its copy (vka_tbuf.c, made in make_images); as a storage image, not done
                    if (!storage) v = vka_tbuf_image_view(tid, r[i].dim);
                    else { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 8) VRED("shader %016llx binding %u: buffer texture ID %d bound as a storage image: not done, it reads and writes nothing", (unsigned long long)sh->key, r[i].binding, tid); }
                    if (!v && !V.null_desc) v = placeholder(r[i].dim, storage);
                    if (!v && !V.null_desc) { VRED_ONCE("an unbound image of shape %#x and no null descriptors: the draw is skipped", r[i].dim); g_skip_dev[VKS_FEATURE]++; return 0; }
                    tid = 0;
                } else if (tid) v = vka_tex_id_view_samp_rec(tid, storage ? 0 : r[i].sid, g_cb, r[i].dim, wbf_view_of_binding(storage, r[i].flags, DMSH_VK_BF_RW), &lay, &nearest);   // (a shader image only read: not a GPU write)
                if (tid && v) class_note(sh, st, &r[i], tid, storage);
                if (tid && st == 1) vka_fgui_tex(sh->key, tid);   // the UI composite's layer
                if (tid) tex_peek(sh->key, st, &r[i], v, storage);
                // A 2D texture in a 3D or cube slot: what the game leaves bound where a shader's branch does not sample (DKB's materials keep a 1x1 2D texture in their volume slot 12).
                // It reads as unbound, zeros, as nvn_mtl.m's zero 3D / zero cube fallback does; noted once. Other mismatches are reported
                int dd = r[i].dim & DMSH_VK_DIM_MASK, tt = tid && !v ? vka_tex_id_target(tid) : -1;
                if (tid && !v && (((dd == 2 || dd == 3) && (tt == NVN_TEXTURE_TARGET_2D || tt == NVN_TEXTURE_TARGET_2D_ARRAY)) || (dd == 3 && !vka_tex_id_can_cube(tid)))) {
                    static _Atomic int noted; if (!atomic_exchange(&noted, 1)) { char why[320]; vka_tex_id_desc(tid, why, sizeof why);
                        VLOG("%s binding fallback: shader %016llx binding %u, texture ID %d (%s): it reads as zeros (the shader may leave it unused)", dd == 2 ? "3D" : "cube", (unsigned long long)sh->key, r[i].binding, tid, why); }
                } else if (tid && !v) { static _Atomic int nm; if (atomic_fetch_add(&nm, 1) < 8) { char why[320]; vka_tex_id_desc(tid, why, sizeof why);
                    VRED("shader %016llx binding %u: texture ID %d has no view of shape %#x%s: it reads as unbound (%s)", (unsigned long long)sh->key, r[i].binding, tid, r[i].dim, storage ? " (storage)" : "", why); } }
                if (!v && !V.null_desc) v = placeholder(r[i].dim, storage);
                if (!v && !V.null_desc) { VRED_ONCE("an unbound image of shape %#x and no null descriptors: the draw is skipped", r[i].dim); g_skip_dev[VKS_FEATURE]++; return 0; }
            }
            if (r[i].desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLER) {
                int integer = r[i].desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                            && (r[i].dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT));
                int variant = integer ? 1 : nearest ? 2 : 0;
                s = r[i].sid > 0 ? vka_samp_id_rec(r[i].sid, variant)
                  : r[i].sid == VKA_SID_POOL_ZERO && !variant ? vka_samp_pool_zero() : VK_NULL_HANDLE;
                if (!s) s = vka_samp_default();
            }
            *ii = (VkDescriptorImageInfo){s, v, lay};
            w->pImageInfo = ii; if (g_prof) { g_ps[4] += cntvct() - ti_; g_ps[5]++; }
            break; }
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: {   // a buffer texture over guest memory (vka_tbuf.c)
            int storage = r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
            VkBufferView bv = (r[i].what == VKA_R_TBUF || r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG) && r[i].tid ? vka_tbuf_view(r[i].tid, storage, r[i].dim & DMSH_VK_DIM_UINT ? 1 : r[i].dim & DMSH_VK_DIM_SINT ? 2 : 0, sh->e->key, st, r[i].binding,
                                sh->tb_mask >> (r[i].binding % DMSH_VK_STAGE_BINDINGS) & 1 ? &skip[r[i].binding % DMSH_VK_STAGE_BINDINGS] : NULL) : VK_NULL_HANDLE;
            if (!bv && sh->tb_mask) skip[r[i].binding % DMSH_VK_STAGE_BINDINGS] = 0;   // (no view: its size is 0, not less)
            if (!bv && !V.null_desc) { VRED_ONCE("an unbound texel buffer and no null descriptors: the draw is skipped"); g_skip_dev[VKS_FEATURE]++; return 0; }
            g_w.bv[k] = bv; w->pTexelBufferView = &g_w.bv[k];
            break; }
        default: VRED_ONCE("descriptor type %u in a binding record", r[i].desc); return 0;
        }
        g_w.n++;
    }
    if (sh->tb_mask) {   // (also when every view starts at its buffer: the layout has the block)
        if (g_w.n == 512) { VRED_ONCE("more than 512 descriptors in one draw"); return 0; }
        uint32_t k = g_w.n; if (!tb_skips(st, skip, &g_w.bi[k])) return 0;
        g_w.ad[k] = 0; g_w.dim[k] = 0; g_w.n++;
        g_w.w[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = VKA_TB_SKIP_BINDING(sh->e->stage), .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &g_w.bi[k]};
    }
    return 1;
}
// Each stage's bindings, walked once a draw or dispatch (walk_all): the images first used are made from them (make_images), then set 0 is written from them (bind_sets)
static struct { int n[VKA_NSTAGE], pool[VKA_NSTAGE]; char why[VKA_NSTAGE][200]; vka_res r[VKA_NSTAGE][VKA_STAGE_DESCRIPTORS]; } g_wk;
static void walk_all(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE]) {
    uint64_t t0_ = (g_prof || g_cost) ? cntvct() : 0;
    vka_texu_elem = VKA_ENV("DM_VK_TEXU_ELEM", 1);   // see vka_bind.h (live, A/B)
    for (int st = 0; st < VKA_NSTAGE; st++) {
        vka_shader *s = sh[st]; g_wk.n[st] = 0; g_wk.pool[st] = 0; if (!s) continue;
        g_wk.n[st] = vka_walk(&d->b, st, s->e, s->b, s->lib->h->ssbo_align, V.sb_align, rd_cb, NULL, g_wk.r[st], VKA_STAGE_DESCRIPTORS, &g_wk.pool[st], g_wk.why[st], sizeof g_wk.why[st]);
        // A c2 array is a typed view of the full, mixed handle table. Other dimensions have no element in this view.
        // Keep their array indices and fill them with the usual null/zero descriptor, without preparing their images.
        for (int i = 0; i < g_wk.n[st]; i++) {
            vka_res *r = &g_wk.r[st][i];
            if (r->kind == DMSH_VK_KIND_TEX_C2A && r->what == VKA_R_TEX && r->tid &&
                (r->desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || r->desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) &&
                vka_tex_id_3d_mismatch(r->tid, r->dim)) {
                r->what = VKA_R_NULL;
                r->tid = 0;
            }
        }
    }
    record_stage(0, t0_);
}
// A graphics stage's float textures and images bound to texture views of an integer format (an R16G16_UINT, R32_UINT or RGBA8_UINT view): on the Switch the shader gets the
// integers' bits in its registers; the translator types them float (no shader facts), and a float view of the same size in their place (vka_tex.c class_twin) converts
// them (as half floats, as normalized bytes; an R32 float view may flush denormal or NaN patterns). So the draw's pipeline takes the stage's module with those bindings
// retyped (vka_shader_tex_module, vka_pso.c pstate_fill) and their records ask for views of the integer class. From the walk (walk_all, just before); a stage whose module
// the rewrite refuses keeps the class twins. DM_VK_TEX_RETYPE=0 (live): never, as before
static void tex_masks(vka_shader *const sh[VKA_NSTAGE], uint64_t tu[5], uint64_t ts[5]) {
    if (!VKA_ENV("DM_VK_TEX_RETYPE", 1)) return;
    static const int st_of[] = {0, 1, 2, 3, 4, 6, 7};
    for (size_t j = 0; j < sizeof st_of / sizeof *st_of; j++) {
        int st = st_of[j]; vka_shader *s = sh[st]; if (!s) continue;
        int rg = vka_shader_tex_range(s); if (rg < 0 || rg >= 5) continue;
        vka_res *r = g_wk.r[st]; uint64_t um = 0, sm = 0, fm = 0, lo = (uint64_t)rg * DMSH_VK_STAGE_BINDINGS;
        for (int i = 0; i < g_wk.n[st]; i++) {
            if ((r[i].what != VKA_R_TEX && r[i].what != VKA_R_IMG) || !r[i].tid || (r[i].dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT))) continue;
            if (r[i].desc != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && r[i].desc != VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE && r[i].desc != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                && r[i].desc != VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER && r[i].desc != VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER) continue;   // (a buffer texture: its texel buffer view is of its own format, vka_tbuf.c)
            if (r[i].binding < lo || r[i].binding >= lo + 64) continue;
            int c = vka_tex_id_class_rec(r[i].tid); uint64_t bit = 1ull << (r[i].binding - lo);
            if (r[i].elem) fm |= bit;   // (an array binding keeps its float type)
            if (c == 1) um |= bit; else if (c == 2) sm |= bit; else fm |= bit;
        }
        uint64_t mixed = (um & sm) | ((um | sm) & fm); um &= ~mixed; sm &= ~mixed;
        if (!(um | sm)) continue;
        vka_texmod_key tk = {DMSH_VK_MOD_BASE, 0, 0, 0, 0, -1, um, sm, 0, 0, 0};   // (the rewrite's check on the base module; the pipeline's own module is made in pstate_fill)
        if (!vka_shader_tex_module(s, &tk)) continue;
        tu[rg] |= um; ts[rg] |= sm;
        for (int i = 0; i < g_wk.n[st]; i++) if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG) && r[i].binding >= lo && r[i].binding < lo + 64 && ((um | sm) >> (r[i].binding - lo) & 1))
            r[i].dim |= um >> (r[i].binding - lo) & 1 ? DMSH_VK_DIM_UINT : DMSH_VK_DIM_SINT;
    }
}
// Writes set 0 from the walk (walk_all, just before) and binds it (and set 1 for shaders that read the pools). c0: where the compute stage's c0 went (an indirect dispatch copies its counts there)
// The last push descriptor set per bind point, as the words that decide it (layout, each write's binding, type and count, each descriptor's info): a draw whose writes
// are the same word for word skips its push (DM_VK_PUSH_DEDUP=0: every draw pushes). Pushed descriptors stay bound across draws and pipeline binds while the layout stays
// the same (Vulkan's pipeline layout compatibility); a new command buffer or a set bound in their place forgets them (vka_dyn_invalidate, bind_sets)
static vkap_key g_push_keys[2][VKAP_MAX];
static vkap_state g_pd[2] = {{.w = g_push_keys[0]}, {.w = g_push_keys[1]}};
static uint64_t g_pd_skip, g_pd_push, g_pd_skip_all, g_pd_push_all, g_pd_delta_w, g_pd_delta_all;
// The replay statistics' line: driver segments bound again (DM_VK_DRV_MEMO) and pushes skipped (DM_VK_PUSH_DEDUP) since the last line
void vka_drv_memo_stats(char *b, size_t n) {
    static uint64_t h0, m0, s0, p0;
    uint64_t h = g_dm_hit - h0, m = g_dm_miss - m0, sk = g_pd_skip_all - s0, pu = g_pd_push_all - p0;
    h0 = g_dm_hit; m0 = g_dm_miss; s0 = g_pd_skip_all; p0 = g_pd_push_all;
    if (!h && !m && !sk && !pu) { if (n) b[0] = 0; return; }
    snprintf(b, n, "descriptors: driver segments %.0f %% the same bytes as the draw before (bound again: DM_VK_DRV_MEMO); push descriptor sets %.0f %% skipped as the same (DM_VK_PUSH_DEDUP); "
             "partial pushes (DM_VK_PUSH_DELTA) wrote %.0f %% of their descriptors", h + m ? 100.0 * h / (double)(h + m) : 0.0, sk + pu ? 100.0 * sk / (double)(sk + pu) : 0.0,
             g_pd_delta_all ? 100.0 * g_pd_delta_w / (double)g_pd_delta_all : 0.0);
    g_pd_delta_w = g_pd_delta_all = 0;
}
static VkWriteDescriptorSet g_dw[VKAP_MAX]; static uint32_t g_dwn;
static int push_same(VkPipelineBindPoint bp, VkPipelineLayout layout) {
    g_dwn = 0;
    int dedup = VKA_ENV("DM_VK_PUSH_DEDUP", 1);
    int delta = VKA_ENV("DM_VK_PUSH_DELTA", V.driver_id == VK_DRIVER_ID_MESA_TURNIP || V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY);
    vkap_state *prev = &g_pd[bp == VK_PIPELINE_BIND_POINT_COMPUTE];
    int count = g_replay_variant == VKAP_COMBINED
        ? vkap_diff(prev, layout, g_w.w, g_w.n, dedup, delta, g_dw)
        : vkap_snapshot(prev, layout, g_w.w, g_w.n, dedup, delta, g_dw);
    if (!count) { g_pd_skip++; g_pd_skip_all++; return 1; }
    g_pd_push++; g_pd_push_all++;
    if (count > 0) {
        g_dwn = (uint32_t)count;
        g_pd_delta_w += g_dwn; g_pd_delta_all += g_w.n;
        return 2;
    }
    return 0;
}
static int g_sets_dry, g_dry_pool;   // DM_VK_INSTANCE: bind_sets only builds the writes (g_w) when g_sets_dry is set, and sets_push binds them later
// A set written with vkUpdateDescriptorSets (a layout with more descriptors than maxPushDescriptors) gets no null descriptor: an unbound image takes a placeholder (the
// 1x1 zero images of a device without null descriptors, placeholder()), an unbound buffer the zero or sink span. Null descriptors are valid there with robustness2's
// nullDescriptor, but Qualcomm's driver (Adreno 740, 1.3.128 build 69e13475cb) dereferences a null image view or buffer in vkUpdateDescriptorSets (SIGSEGV at 0x48,
// vkUpdateDescriptorSets+376: issue #249, Ocarina of Time in water and at area transitions) and takes the compositor down with it; its push descriptors take the same
// nulls. A workaround for that driver, made for every driver since it is valid everywhere and reads the same zeros: pushed sets keep their null descriptors.
// Texel buffers (bound only as null here) and 1D or multisampled images (no placeholder) stay null. DM_VK_SET_NULLS=1 writes null descriptors into sets as before
static void set_no_nulls(void) {
    static int on = -1; if (on < 0) on = !VKA_ENV("DM_VK_SET_NULLS", 0);
    if (!on || !V.null_desc) return;   // (without null descriptors stage_writes already wrote placeholders)
    VkImageView placeholder(uint8_t dim, int storage);
    for (uint32_t k = 0; k < g_w.n; k++) {
        VkWriteDescriptorSet *w = &g_w.w[k];
        if (w->pImageInfo && w->descriptorType != VK_DESCRIPTOR_TYPE_SAMPLER && !w->pImageInfo->imageView) {
            VkImageView v = placeholder(g_w.dim[k], w->descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
            if (v) { g_w.ii[k].imageView = v; g_w.ii[k].imageLayout = VK_IMAGE_LAYOUT_GENERAL; w->pImageInfo = &g_w.ii[k]; }
        } else if (w->pBufferInfo && !w->pBufferInfo->buffer) {
            int st = w->descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            g_w.bi[k] = (VkDescriptorBufferInfo){st ? g_sink.buf : g_zero.buf, st ? g_sink.off : g_zero.off, 65536}; w->pBufferInfo = &g_w.bi[k];
        }
    }
}
// The writes of g_w bound: pushed (only what changed since the last push) or as a set, and the texture pool set
static int sets_push(const vka_layout *lay, VkPipelineBindPoint bp, int any_pool) {
    uint64_t t2_ = (g_prof || g_cost) ? cntvct() : 0;
    if (lay->push) {
        int ps = g_w.n ? push_same(bp, lay->layout) : 1;
        if (g_cost) {
            g_cost->compare += cntvct() - t2_;
            g_cost->offered += g_w.n;
            g_cost->emitted += ps == 0 ? g_w.n : ps == 2 ? g_dwn : 0;
        }
        if (ps == 0) vk.vkCmdPushDescriptorSetKHR(g_cb, bp, lay->layout, 0, g_w.n, g_w.w);
        else if (ps == 2) vk.vkCmdPushDescriptorSetKHR(g_cb, bp, lay->layout, 0, g_dwn, g_dw);
    } else {
        g_pd[bp == VK_PIPELINE_BIND_POINT_COMPUTE].n = 0;   // set 0 bound as a set: the last push is no longer what the draws see
        VkDescriptorSet set = vka_draw_set_alloc(lay->set0); if (!set) return 0;
        for (uint32_t i = 0; i < g_w.n; i++) g_w.w[i].dstSet = set;
        set_no_nulls();
        if (g_w.n) vk.vkUpdateDescriptorSets(V.dev, g_w.n, g_w.w, 0, NULL);
        vk.vkCmdBindDescriptorSets(g_cb, bp, lay->layout, 0, 1, &set, 0, NULL);
    }
    record_stage(2, t2_);
    if (any_pool) vka_tex_pfb_draw();   // (its pool reads are reported: this submission copies the bitmap out, vka_tex.c "Texture pool reads")
    if (any_pool) {   // set 1 the pool, and in the same call set 2 the pool reads' bitmap when they are reported (vka_tex.c "Texture pool reads")
        VkDescriptorSet ps[2] = {vka_bindless_set(), vka_pfb_set()};
        if (ps[0]) vk.vkCmdBindDescriptorSets(g_cb, bp, lay->layout, 1, ps[1] ? 2 : 1, ps, 0, NULL); else VRED_ONCE("a shader reads the texture pool and there is no pool set");
    }
    return 1;
}
static void memu_bind_arena(void);
static int bind_sets(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, VkPipelineBindPoint bp, c0_at *c0) {
    g_w.n = 0;
    int any_pool = 0;
    uint64_t t1_ = (g_prof || g_cost) ? cntvct() : 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        vka_shader *s = sh[st]; if (!s) continue;
        if (st == 1 && d->rast_discard) continue;   // no fragments: its stage's records are not read (the layout keeps them unwritten: partially bound is not needed for push descriptors)
        int n = g_wk.n[st];
        if (n < 0) { static _Atomic int k; if (atomic_fetch_add(&k, 1) < 16) VRED("shader %016llx: %s; skipped", (unsigned long long)s->key, g_wk.why[st]); return 0; }
        any_pool |= g_wk.pool[st];
        int depth_copy = st == 1 && V.qcom_old && s->key == DM_GAME_DEPTH_COPY_FS &&
                         sh[0] && sh[0]->key == DM_GAME_DEPTH_COPY_VS && !sh[2] && !sh[3] && !sh[4] && (!R.ncolor || R.depth_color || R.mask_color) && R.df &&
                         vka_depth_copy_module(s->lib, s->e);
        uint64_t start = g_cost && st < 2 ? cntvct() : 0;
        uint32_t before = g_w.n;
        if (!stage_writes(d, st, s, g_wk.r[st], n, g_wk.pool[st], st == 5 ? c0 : NULL, depth_copy)) return 0;
        if (g_cost && st < 2) {
            uint64_t dt = cntvct() - start;
            if (st == 0) { g_cost->vs_write += dt; g_cost->vs_count += g_w.n - before; }
            else { g_cost->fs_write += dt; g_cost->fs_count += g_w.n - before; }
        }
    }
    record_stage(1, t1_);
    if (sh[2] && sh[2]->gs_fx > 0 && bp == VK_PIPELINE_BIND_POINT_GRAPHICS) {   // the claim words, zeroed (vka_spv_gs_claim); bound also when the draw takes no claim (the layout has them)
        if (g_w.n == VKAP_MAX) { VRED_ONCE("more than %d descriptors in one draw", VKAP_MAX); return 0; }
        VkDeviceSize n = 4 * (VkDeviceSize)(g_claim_words ? g_claim_words : 1); vka_span cs;
        if (!vka_scratch(n, V.sb_align, &cs)) return 0;
        memset(cs.ptr, 0, (size_t)n);
        uint32_t k = g_w.n++;
        g_w.bi[k] = (VkDescriptorBufferInfo){cs.buf, cs.off, n};
        g_w.w[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = VKA_GS_CLAIM_BINDING, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &g_w.bi[k]};
    }
    if (sh[0] && sh[0]->memu == 2 && bp == VK_PIPELINE_BIND_POINT_GRAPHICS) memu_bind_arena();   // a mesh draw through compute: the arena it draws (vka_memu_draw.inc)
    if (g_sets_dry) { g_dry_pool = any_pool; return 1; }   // DM_VK_INSTANCE: the writes only (sets_push binds them)
    return sets_push(lay, bp, any_pool);
}
// Images first used by a draw (from the walk, walk_all), or remade with storage use (vka_tex.c img_storage_upgrade): dry = only whether there is one
static int make_images(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], int dry) {
    (void)d; int any = 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st]) continue;
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_IMG) && r[i].tid
                                                 && (vka_tex_id_pending_rec(r[i].tid, r[i].dim) || (r[i].what == VKA_R_IMG && vka_tex_id_storage_pending(r[i].tid)))) {   // (an image remade with storage use copies its content: outside the pass)
            any = 1; if (dry) return 1;
            vka_tex_id_view(r[i].tid, g_cb, r[i].dim, wbf_view_of_binding(r[i].what == VKA_R_IMG, r[i].flags, DMSH_VK_BF_RW), NULL);
        }
        for (int i = 0; i < g_wk.n[st]; i++) if (r[i].what == VKA_R_TEX && r[i].tid && vka_tbuf_pending(r[i].tid, r[i].dim)) {   // a buffer texture read as an image: its copy (vka_tbuf.c), outside the pass
            any = 1; if (dry) return 1;
            vka_tbuf_refresh(r[i].tid, r[i].dim, g_cb);
        }
    }
    return any;
}

// The draw writes memory: a storage buffer or image it writes, raw global stores (their write log), a geometry shader's claimed writes (from the walk, walk_all)
static int draw_writes(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {
    if (sh[2] && sh[2]->gs_fx > 0) return 1;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        if (g_wk.n[st] < 0) return 1;   // A failed resource walk may have missed a write.
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) if ((r[i].flags & DMSH_VK_BF_RW) || r[i].what == VKA_R_IMG || r[i].what == VKA_R_GMEM_LOG) return 1;
    }
    return 0;
}
// After a game barrier taken inside the pass (vka_rp_game_barrier): this draw needs the pass ended first when it writes memory (earlier draws of the pass may read what it
// overwrites), reads the texture pool directly (any texture, the pass's targets among them), or samples a texture whose image the pass draws into
static int bar_hazard(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {
    if (draw_writes(sh, d)) return 1;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        if (g_wk.pool[st] || g_wk.n[st] < 0) return 1;
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st]; i++) if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_TBUF) && r[i].tid && vka_tex_id_in_pass_rec(r[i].tid, r[i].dim)) return 1;
    }
    return 0;
}
static unsigned depth_sampled(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {   // the planes (vka_dsplanes.h) of the pass's depth / stencil attachment the draw samples
    unsigned p = 0;
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        const vka_res *r = g_wk.r[st];
        for (int i = 0; i < g_wk.n[st] && p != VKDS_BOTH; i++)
            if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_TBUF) && r[i].tid && vka_tex_id_in_pass_rec(r[i].tid, r[i].dim) == 2) p |= (unsigned)vka_tex_id_ds_planes(r[i].tid);
    }
    return p;
}
static unsigned stencil_writes(const vka_dstate *d) {   // the stencil plane, when this draw's stencil state changes it (vkds_stencil_writes)
    const unsigned ops[6] = {d->ds.fail_f, d->ds.zfail_f, d->ds.zpass_f, d->ds.fail_b, d->ds.zfail_b, d->ds.zpass_b};
    return vkds_stencil_writes(d->ds.st, d->st_wmask[0], d->st_wmask[1], ops, NVN_STENCIL_OP_KEEP);
}
// Whether the draw must not run in the open pass over its targets: SetRenderTargets of the same targets between a depth write and sampling depth (or sampling depth then
// writing it). Depth and stencil are two planes (vka_dsplanes.h): the pass ends only for a plane written and sampled in it, the plane a sample reads coming from its view
// (vka_tex_id_ds_planes), a stencil write only when an operation changes it; a sample after a continuing SET_RT of a plane the pass has not written reads what the pass
// loaded. DM_VK_ZS_SPLIT=0 (live, default 1): one plane for both, any sample after a continuing SET_RT and any depth or stencil write after a sample, as before. *ds: the planes it samples
static int ds_feedback(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d, unsigned *ds) {
    *ds = (R.rt_cont || R.dread != VKDS_BOTH) ? depth_sampled(sh, d) : 0;
    int hd_ = R.df != VK_FORMAT_UNDEFINED, hs_ = R.sf != VK_FORMAT_UNDEFINED;
    unsigned w = d->rast_discard ? 0 : (hd_ && d->ds.dt && d->ds.dw ? VKDS_DEPTH : 0) | (hs_ ? stencil_writes(d) : 0);
    int dw_ = !d->rast_discard && ((hd_ && d->ds.dt && d->ds.dw) || (hs_ && d->ds.st && (d->st_wmask[0] || d->st_wmask[1])));
    return VKA_ENV("DM_VK_ZS_SPLIT", 1) ? vkds_end(R.rt_cont, *ds, w, (R.zwrote ? VKDS_DEPTH : 0) | (R.swrote ? VKDS_STENCIL : 0), (unsigned)R.dread)
                                        : (*ds && R.rt_cont) || (dw_ && R.dread);
}
// When inline updates are deferred in UB: a draw with raw global memory access, or whose storage, vertex, index or indirect buffer overlaps UB, or whose overlapping UBO has an uncompleted opaque GPU write, ends the pass first
static int ub_hazard(const vka_dstate *d, vka_shader *const sh[VKA_NSTAGE], int mesh, const p_draw *dw, const p_draw_idx *di) {
    for (int st = 0; st < VKA_NSTAGE; st++) {
        if (!sh[st] || (st == 1 && d->rast_discard)) continue;
        if (g_wk.n[st] < 0) return 1;
        const vka_res *r = g_wk.r[st];
        // Raw global memory (loads or stores through guest addresses, no descriptor: the address table is bound) could read or write the range of a deferred update, which is only
        // in guest RAM at the pass end: its addresses are not known here, so such a draw ends the pass first
        for (int i = 0; i < g_wk.n[st]; i++) if (r[i].what == VKA_R_GMEM_MAP) {
            static int n_gm; if (n_gm++ < 8) VLOG("pass ended: a draw with raw global memory access while inline uniform updates are deferred (%d so far)", n_gm);
            return 1;
        }
        for (int i = 0; i < g_wk.n[st]; i++) {
            if (r[i].what != VKA_R_BUF) continue;
            if (r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
                if (ub_overlaps(r[i].addr, r[i].size ? r[i].size : V.sb_range)) return 1;
            } else if (r[i].desc == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) {
                uint64_t sz = !r[i].size || r[i].size > V.ub_range ? (r[i].size ? V.ub_range : (65536 < V.ub_range ? 65536 : V.ub_range)) : r[i].size;
                if (ub_overlaps(r[i].addr, sz) && !vka_tex_gw_read(r[i].addr, sz, NULL)) return 1;
            }
        }
    }
    if (!mesh) {
        for (int st = 0; st < 16; st++) if (d->vbuf[st].address && ub_overlaps(d->vbuf[st].address, d->vbuf[st].size ? d->vbuf[st].size : 65536)) return 1;
        if (di && di->ibuf) {
            size_t isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
            if (ub_overlaps(di->ibuf, di->ind ? 65536 : isz * (uint64_t)(di->count > 0 ? di->count : 1))) return 1;
        }
    }
    uint64_t ind = dw ? dw->ind : di ? di->ind : 0;
    return ind && ub_overlaps(ind, 20);
}

// ---------- Draws ----------
// A program's shaders by its serial (a program that gets new shaders gets a new serial, hle_nvn.c), remembered for the draws after: the shader table's lock and lookup
// were taken once per stage of every draw
static struct { uint64_t serial; unsigned gen; vka_progsh ps; } g_pm[64];
static int resolve(const prog_t *p, int st, vka_shader **out, unsigned *bad) {
    *out = NULL; if (!p) return 1;
    vka_progsh ps;
    uint64_t sr = p->serial; typeof(g_pm[0]) *m = &g_pm[(sr ^ sr >> 6) & 63];
    unsigned gen = vka_layer_gen();
    if (sr && m->serial == sr && (m->gen == gen || (!m->ps.uses_layer && !(m->ps.bad & VKA_BAD_MISSING)))) ps = m->ps;
    else { if (!vka_prog_shaders(p, &ps)) return 0; if (sr) { m->serial = sr; m->gen = gen; m->ps = ps; } }
    if (ps.bad & (1u << st | VKA_BAD_MISSING)) { *bad |= 1u << st | (ps.bad & VKA_BAD_MISSING); return 1; }   // (VKA_BAD_MISSING kept: not the device's cause)
    *out = ps.sh[st]; return 1;
}
// Vertex input: an attribute per input location the vertex shader reads (Location = NVN attribute index), each from its stream; an input no attribute feeds reads the
// default buffer (vka_vdef.h, at binding VI.zb with stride 0): (0, 0, 0, 1.0) as raw words when the attribute is absent, zeros when its format is not mapped.
// With VK_EXT_vertex_input_dynamic_state the descriptions are set per draw, else they go into the pipeline key
static struct { VkVertexInputBindingDescription2EXT b[33]; VkVertexInputAttributeDescription2EXT a[32]; uint32_t nb, na, used, zb; int zero; } VI;
static uint32_t g_vi_ser;   // raised at each vin_build: VI may have changed
static void vin_build(const vka_dstate *d, const vka_shader *vs, vka_gkey *k) {
    VI.nb = VI.na = VI.used = 0; VI.zero = 0; g_vi_ser++;
    VI.zb = V.max_vin_bindings > 32 ? 31 : V.max_vin_bindings > 16 ? V.max_vin_bindings - 1 : 15;   // the default buffer's binding: past the 16 streams when the device has room
    for (uint32_t loc = 0; loc < 32; loc++) {
        if (!(vka_vertex_inputs(vs) >> loc & 1)) continue;
        int want = (int)(vs->e->vin_types >> (2 * loc) & 3), changed = 0, retype = 0;
        const va_st *a = (int)loc < d->nattr ? &d->attr[loc] : NULL;
        VkFormat f = a && a->fmt ? vin_format(a->fmt, want, &changed, &retype) : VK_FORMAT_UNDEFINED;
        if (retype == DMSH_VK_TYPE_UINT) k->vin_u |= 1u << loc; else if (retype == DMSH_VK_TYPE_SINT) k->vin_s |= 1u << loc;
        if (a && a->fmt && !f) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("vertex attribute format %#x is not mapped: the input reads zeros", a->fmt); }   // (absent: (0, 0, 0, 1.0))
        if (changed) { static uint64_t seen[4]; unsigned b = a->fmt & 255; if (!(seen[b >> 6] >> (b & 63) & 1)) { seen[b >> 6] |= 1ull << (b & 63);
            VRED("vertex attribute format %#x feeds a %s input: bound as VkFormat %d of that class (values may differ from Maxwell's fetch)", a->fmt, want == 0 ? "float" : want == 1 ? "sint" : "uint", f); } }
        if (!f) {
            f = want == DMSH_VK_TYPE_UINT ? VK_FORMAT_R32G32B32A32_UINT : want == DMSH_VK_TYPE_SINT ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_SFLOAT;
            // 4 x 32 bits of the input's type: the words unchanged (W = 0x3f800000 for integer inputs too, vka_vdef.h)
            VI.a[VI.na++] = (VkVertexInputAttributeDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT, NULL, loc, VI.zb, f, vka_vdef_offset(a ? a->fmt : 0)};
            VI.zero = 1; continue;
        }
        uint32_t st = a->stream & 15;
        VI.a[VI.na++] = (VkVertexInputAttributeDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT, NULL, loc, st, f, a->offset};
        VI.used |= 1u << st;
    }
    for (uint32_t st = 0; st < 16; st++) if (VI.used >> st & 1) {
        uint32_t div = d->stream[st].divisor;
        if (div > 1 && !V.divisor) { VRED_ONCE("instance divisor %u and no vertexAttributeInstanceRateDivisor: drawn with divisor 1", div); div = 1; }
        VI.b[VI.nb++] = (VkVertexInputBindingDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT, NULL, st, d->stream[st].stride,
                                                               div ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX, div ? div : 1};
    }
    if (VI.zero) VI.b[VI.nb++] = (VkVertexInputBindingDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT, NULL, VI.zb, 0, VK_VERTEX_INPUT_RATE_VERTEX, 1};
    if (!V.vin_dyn) {
        k->vin_static = 1;
        for (uint32_t i = 0; i < VI.na; i++) { uint32_t l = VI.a[i].location; k->va[l].fmt = VI.a[i].format; k->va[l].offset = VI.a[i].offset; k->va[l].binding = (uint8_t)VI.a[i].binding; k->va[l].used = 1; }
        for (uint32_t i = 0; i < VI.nb; i++) { uint32_t b = VI.b[i].binding; k->vb[b].stride = VI.b[i].stride; k->vb[b].divisor = VI.b[i].inputRate ? VI.b[i].divisor : 0; k->vb[b].used = 1; }
    }
}
// The vertex buffers the command buffer holds (slot: buffer, offset, size): a draw binds only the slots that changed, consecutive ones in one call. Vulkan keeps vertex
// buffer bindings across pipeline binds and passes for the life of the command buffer; forgotten with the dynamic state (vka_dyn_invalidate: a new command buffer or
// part). Profile p2: vin_bind was 13 % of the replay thread, one vkCmdBindVertexBuffers2 a stream a draw. DM_VK_VB_FILTER=0 (live): every slot every draw
static struct { int valid, vin_stale; VkBuffer b[33]; VkDeviceSize o[33], sz[33]; uint32_t vnb, vna; VkVertexInputBindingDescription2EXT vb[33]; VkVertexInputAttributeDescription2EXT va[32]; } VB;
static void vb_set(uint32_t slot, VkBuffer b, VkDeviceSize o, VkDeviceSize sz, uint32_t *n0, uint32_t *nn, VkBuffer *rb, VkDeviceSize *ro, VkDeviceSize *rs) {
    if (slot >= 33) return;
    if (VB.valid && g_vb_filter && VB.b[slot] == b && VB.o[slot] == o && VB.sz[slot] == sz) return;
    VB.b[slot] = b; VB.o[slot] = o; VB.sz[slot] = sz;
    if (*nn && *n0 + *nn != slot) { vk.vkCmdBindVertexBuffers2(g_cb, *n0, *nn, rb, ro, rs, NULL); *nn = 0; }   // a run ends: bound in one call
    if (!*nn) *n0 = slot;
    rb[*nn] = b; ro[*nn] = o; rs[*nn] = sz; (*nn)++;
}
uint64_t nvn_sparse_gen(void);
// Replay thread only. Keep complete bindings, leaving partial and implicit-size
// requests on the usual placement path. Sample generations before any placement.
static uint64_t vertex_run(unsigned st, uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    typedef struct { uint64_t addr, size, sg, vp; VkBuffer buf; VkDeviceSize off; } binding;
    static binding streams[16];
    binding *last = &streams[st];
    uint64_t sg = vka_mem_gen(), vp = nvn_sparse_gen();
    if (size && last->addr == addr && last->size == size && last->sg == sg && last->vp == vp) {
        *buf = last->buf; *off = last->off;
        return size;
    }
    uint64_t len = size ? size : 1ull << 30;
    uint64_t run = vka_gpu_addr_run(addr, len, buf, off);
    if (!run) {
        mtl_pool_need((const void *)(uintptr_t)addr, size ? size : 1, "a vertex stream");
        run = vka_gpu_addr_run(addr, len, buf, off);
    }
    if (size && run == size) *last = (binding){addr, size, sg, vp, *buf, *off};
    return run;
}
static void vin_bind(const vka_dstate *d) {
    if (!VB.valid) memset(&VB, 0, sizeof VB);
    // The vertex input state too only when it changed (it was set every draw: up to 65 descriptions copied into the encoder's ring and the driver), and again after
    // every pipeline bind: Vulkan keeps dynamic vertex input across vkCmdBindPipeline, but drivers have lost it there before (hardening; the buffers stay filtered)
    if (V.vin_dyn) {
        int same = VB.valid && !VB.vin_stale && g_vb_filter && VB.vnb == VI.nb && VB.vna == VI.na && !memcmp(VB.vb, VI.b, VI.nb * sizeof *VI.b) && !memcmp(VB.va, VI.a, VI.na * sizeof *VI.a);
        if (!same) { vk.vkCmdSetVertexInputEXT(g_cb, VI.nb, VI.b, VI.na, VI.a); VB.vnb = VI.nb; VB.vna = VI.na; memcpy(VB.vb, VI.b, VI.nb * sizeof *VI.b); memcpy(VB.va, VI.a, VI.na * sizeof *VI.a); }
        VB.vin_stale = 0;
    }
    VkBuffer rb[33]; VkDeviceSize ro[33], rs[33]; uint32_t n0 = 0, nn = 0;
    for (uint32_t st = 0; st < 16; st++) if (VI.used >> st & 1) {   // each stream at its address, as far as it is bound and placed
        VkBuffer b = g_zero.buf; VkDeviceSize o = g_zero.off, sz = 65536;
        uint64_t addr = d->vbuf[st].address, size = d->vbuf[st].size;
        if (addr) { VkBuffer cb; VkDeviceSize co; uint64_t run = vertex_run(st, addr, size, &cb, &co);
                    if (run) { b = cb; o = co; sz = run; } else VRED_ONCE("vertex stream at %#llx is not in placed guest RAM: it reads zeros", (unsigned long long)addr); }
        vb_set(st, b, o, sz, &n0, &nn, rb, ro, rs);
    }
    if (VI.zero) vb_set(VI.zb, g_vdef.buf, g_vdef.off, VKA_VDEF_SIZE, &n0, &nn, rb, ro, rs);
    if (nn) vk.vkCmdBindVertexBuffers2(g_cb, n0, nn, rb, ro, rs, NULL);
    VB.valid = 1;
}
// The vertex input unchanged since the last draw (DM_VK_VIN_SKIP, live from the next submission, default 1; 0: built and compared every draw, as before). With vertex input
// dynamic state the descriptions (VI) are a function of the vertex shader and the attribute and stream records alone (vin_build), so a draw with the same shader and no
// such record since (d->s_vfmt) keeps VI and the key's retyped inputs (VC). And vin_bind of an unchanged VI, with no vertex buffer record since (d->s_vbuf) and no segment
// come or gone and no sparse mappings changed, into a command buffer that holds what the last vin_bind bound (VB.valid, no pipeline bind since: vin_stale), sets and
// binds nothing (every slot equal to the bound one, DM_VK_VB_FILTER), so it is not run (VBC). Any other vin_bind (an instanced run's) forgets VBC
static uint64_t g_vin_kept, g_vin_built, g_vb_kept, g_vb_bound;
static struct { int valid; const vka_shader *vs; uint64_t s_vfmt; uint32_t vin_u, vin_s; } VC;
static struct { int valid; uint32_t ser; uint64_t s_vbuf, mg, vp; } VBC;
static void vin_build_kept(const vka_dstate *d, const vka_shader *vs, vka_gkey *k) {
    if (g_vin_skip && V.vin_dyn && VC.valid && VC.vs == vs && VC.s_vfmt == d->s_vfmt) { k->vin_u = VC.vin_u; k->vin_s = VC.vin_s; g_vin_kept++; return; }
    vin_build(d, vs, k); g_vin_built++;
    VC.valid = 1; VC.vs = vs; VC.s_vfmt = d->s_vfmt; VC.vin_u = k->vin_u; VC.vin_s = k->vin_s;
}
static void vin_bind_kept(const vka_dstate *d) {
    uint64_t mg = vka_mem_gen(), vp = nvn_sparse_gen();
    if (g_vin_skip && V.vin_dyn && g_vb_filter && VB.valid && !VB.vin_stale && VBC.valid && VBC.ser == g_vi_ser && VBC.s_vbuf == d->s_vbuf && VBC.mg == mg && VBC.vp == vp) { g_vb_kept++; return; }
    vin_bind(d); g_vb_bound++;
    VBC.valid = 1; VBC.ser = g_vi_ser; VBC.s_vbuf = d->s_vbuf; VBC.mg = mg; VBC.vp = vp;
}

// The guest indices of an indexed draw as 32-bit values (the CPU's view): for primitives Vulkan has no topology for and 8-bit indices on a device without them
static uint32_t *read_indices(uint64_t addr, int itype, uint32_t count) {
    size_t isz = itype == 0 ? 1 : itype == 1 ? 2 : 4;
    uint32_t *o = malloc((size_t)count * sizeof *o + 4);
    if (!o) return NULL;
    if (isz == sizeof *o) {
        if (cpu_read(addr, o, isz * count)) return o;
        free(o);
        return NULL;
    }
    void *raw = malloc(isz * count + 4);
    if (!raw || !cpu_read(addr, raw, isz * count)) { free(raw); free(o); return NULL; }
    if (isz == 1) {
        const uint8_t *src = raw;
        for (uint32_t i = 0; i < count; i++) o[i] = src[i];
    } else {
        const uint16_t *src = raw;
        for (uint32_t i = 0; i < count; i++) o[i] = src[i];
    }
    free(raw); return o;
}

// The dynamic state the command buffer holds: each draw sets only what changed (the draw path set some 25 states a draw). Valid from the first draw of a submission until
// something else binds a graphics pipeline with static state (the masked stencil clear: vka_dyn_invalidate) or the submission ends; every graphics pipeline of the draws has
// the same dynamic states (vka_pso.c), so binding one keeps them, except a mesh pipeline, which has no topology or primitive restart (vka_draw resets DY.topo / DY.pr after one)
static struct { int valid, last_mesh; VkPipeline pipe; VkViewport vp; VkRect2D sc; uint32_t cull, ff, topo, dt, dw, dc, dbt, stt, dbe, rd, pr, sop[8], smask[6]; float db[3], bc[4], dbb[2]; } DY;
#define DY_SET(f, val, call) do { if (!DY.valid || !g_dyn_filter || !state_bits_equal(&DY.f, &(val), sizeof DY.f)) { memcpy(&DY.f, &(val), sizeof DY.f); call; } } while (0)
#define DY_SET1(f, val, call) do { uint32_t v_ = (val); if (!DY.valid || !g_dyn_filter || DY.f != v_) { DY.f = v_; call; } } while (0)
// After a graphics pipeline bind the depth, stencil and depth bias states are set again at the draw, whatever the filter remembers (the vertex input state is handled the same way,
// vin_bind). Vulkan keeps dynamic state across a bind of a pipeline that has it dynamic too, but Qualcomm's driver (Adreno 740, V@0676 / driver 0x802a4035) does not keep it
// there: Princess Peach: Showtime!'s shadow cascades (a 4096x2048 D32 pass of alpha-tested draws, then depth-only draws of a pipeline without a fragment shader) hung the
// GPU at the first such frame in every run when the depth-only pipeline's draws took the depth state the filter had skipped; set again after each bind, or with
// DM_VK_DYN_FILTER=0, it did not hang (docs/reference/rendering.md "Dynamic depth state lost at a pipeline bind on Qualcomm's driver"). Which of the states the driver
// drops is not known (each alone was not enough), so all of them; a few calls a pipeline change, on every driver
static void dy_forget_ds(void) {
    DY.dt = DY.dw = DY.dc = DY.dbt = DY.stt = DY.dbe = ~0u;
    memset(DY.sop, 0xff, sizeof DY.sop); memset(DY.smask, 0xff, sizeof DY.smask); memset(DY.db, 0xff, sizeof DY.db); memset(DY.dbb, 0xff, sizeof DY.dbb);
}
// The index buffer the command buffer holds: bound again only when it changes (DM_VK_VB_FILTER), forgotten with the dynamic state
static struct { int valid; VkBuffer b; VkDeviceSize o; VkIndexType t; } IB;
static void ib_bind(VkBuffer b, VkDeviceSize o, VkIndexType t) {
    if (IB.valid && g_vb_filter && IB.b == b && IB.o == o && IB.t == t) return;
    vk.vkCmdBindIndexBuffer(g_cb, b, o, t); IB.valid = 1; IB.b = b; IB.o = o; IB.t = t;
}
static void inst_reset(void);
void vka_compute_push_invalidate(void) { g_pd[1].n = 0; }
int vka_sub_bind_set0(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout pl,
                      VkDescriptorSetLayout dsl, int push, uint32_t n, VkWriteDescriptorSet *w) {
    if (!cb || !pl || n > VKPD_MAX_WRITES || (n && !w)) return 0;
    if (push) {
        if (!vk.vkCmdPushDescriptorSetKHR) return 0;
        if (n) vk.vkCmdPushDescriptorSetKHR(cb, bp, pl, 0, n, w);
    } else {
        if (!dsl) return 0;
        VkDescriptorSet set = vka_draw_set_alloc(dsl);
        if (!set) return 0;
        for (uint32_t i = 0; i < n && i < VKPD_MAX_WRITES; i++) w[i].dstSet = set;
        if (n) vk.vkUpdateDescriptorSets(V.dev, n, w, 0, NULL);
        vk.vkCmdBindDescriptorSets(cb, bp, pl, 0, 1, &set, 0, NULL);
    }
    g_pd[bp == VK_PIPELINE_BIND_POINT_COMPUTE].n = 0;
    return 1;
}
void vka_dyn_invalidate(void) { DY.valid = 0; DY.last_mesh = 0; VB.valid = 0; VBC.valid = 0; IB.valid = 0; g_pd[0].n = g_pd[1].n = 0; inst_reset(); }
#define PT(i) do { if (g_prof) { uint64_t t_ = cntvct(); if ((i) > 0 && g_pt_ph == (i) - 1) g_pt[(i) > 0 ? (i) - 1 : 0] += t_ - g_pt_last; g_pt_last = t_; g_pt_ph = (i); } } while (0)
// ---------- Instanced runs (DM_VK_INSTANCE) ----------
// Donkey Kong Bananza draws many objects as runs of draws that repeat one mesh (the same pipeline, index range, base vertex and vertex streams) and differ only in where one
// 256-byte uniform block sits: the object's constants, read by the vertex shader and by the pixel shader through one binding each, moved by the same amount (a third of the
// level's draws, in runs of 32 on average). On an Adreno 740 (AYN Odin 2 Portal) every draw costs the GPU about 1-1.5 us however small, so such a run
// is drawn as one instanced draw: from its second draw on, the shaders are instanced variants (vka_spv_instance: the block read at data[i + d], d per instance
// from a uint vertex input at location 30, passed to the pixel shader as a flat input), the block is bound as a window from the run's first offset, and each further draw
// only writes its d into the run's table (an instance-rate vertex buffer) and raises the instance count of the run's indirect draw, in host-visible memory before the
// submission. A draw joins only when nothing was recorded since the run's last one (the encoder's call count): anything else closes the run and the draw is drawn alone.
// Variants are rewritten from the library's SPIR-V when a run first asks for them; a pair without both is never instanced. DM_VK_INSTANCE=1 turns the runs on (live; off by default)
enum { INST_LOC = 30, INST_BIND = 31, INST_CAP = 256 };
_Static_assert(INST_LOC == 30 && INST_BIND == 31, "inst_device_ok checks the device limits against these");
typedef struct { uint32_t binding, type; uint64_t a, b, c; } ikw;   // a write as compared: buffer, offset, range / sampler, view, layout
typedef struct {
    int valid; VkPipeline p; VkBuffer ib; VkDeviceSize io; VkIndexType it; uint32_t cnt; int32_t bv; uint64_t mark;
    uint32_t nw; ikw w[64]; uint64_t ad[64];
    uint32_t nb, na, used, zb; int zero; VkVertexInputBindingDescription2EXT b[33]; VkVertexInputAttributeDescription2EXT a[32]; uint64_t va[16], vs[16];
} isnap;
static isnap g_ia;   // the last direct indexed draw drawn alone that a run could start from
static struct { int open; isnap base; VkPipeline ipipe; uint32_t wv, wp; VkDeviceSize win_v, win_p; uint32_t *args, *table, n; uint64_t mark;
    // the fast join (inst_fast): the moved block's uniform slots and their addresses at the run's first draw, the state generation, the draw's own records
    int fast, iv, ip; vka_range uv, up; uint32_t gen; uint64_t ibuf; int32_t prim, itype; int has_rt, has_sc; p_set_rt rt; p_scissor sc; } RUN;
static uint64_t g_inst_runs, g_inst_joined, g_inst_falls, g_inst_fast;
static int inst_snap(isnap *s, VkPipeline p, VkBuffer ib, VkDeviceSize io, VkIndexType it, const p_draw_idx *di, const vka_dstate *d) {
    if (g_w.n > 64) return s->valid = 0;
    s->p = p; s->ib = ib; s->io = io; s->it = it; s->cnt = (uint32_t)di->count; s->bv = di->base_vertex; s->nw = g_w.n;
    for (uint32_t i = 0; i < g_w.n; i++) {
        const VkWriteDescriptorSet *w = &g_w.w[i]; ikw *k = &s->w[i]; k->binding = w->dstBinding | w->dstArrayElement << 16; k->type = w->descriptorType;
        if (w->pBufferInfo) { k->a = (uint64_t)w->pBufferInfo->buffer; k->b = w->pBufferInfo->offset; k->c = w->pBufferInfo->range; }
        else if (w->pImageInfo) { k->a = (uint64_t)w->pImageInfo->sampler; k->b = (uint64_t)w->pImageInfo->imageView; k->c = w->pImageInfo->imageLayout; }
        else { k->a = w->pTexelBufferView ? (uint64_t)*w->pTexelBufferView : 0; k->b = k->c = 0; }
        s->ad[i] = g_w.ad[i];
    }
    s->nb = VI.nb; s->na = VI.na; s->used = VI.used; s->zb = VI.zb; s->zero = VI.zero;
    memcpy(s->b, VI.b, VI.nb * sizeof *VI.b); memcpy(s->a, VI.a, VI.na * sizeof *VI.a);
    for (int st = 0; st < 16; st++) { s->va[st] = VI.used >> st & 1 ? d->vbuf[st].address : 0; s->vs[st] = VI.used >> st & 1 ? d->vbuf[st].size : 0; }
    return s->valid = 1;
}
// The same draw as snapshot s apart from its descriptors: index range, base vertex, vertex input and streams
static int inst_same_draw(const isnap *s, VkBuffer ib, VkDeviceSize io, VkIndexType it, const p_draw_idx *di, const vka_dstate *d) {
    if (!s->valid || s->ib != ib || s->io != io || s->it != it || s->cnt != (uint32_t)di->count || s->bv != di->base_vertex) return 0;
    if (s->nb != VI.nb || s->na != VI.na || s->used != VI.used || s->zb != VI.zb || s->zero != VI.zero) return 0;
    if (memcmp(s->b, VI.b, VI.nb * sizeof *VI.b) || memcmp(s->a, VI.a, VI.na * sizeof *VI.a)) return 0;
    for (int st = 0; st < 16; st++) if (VI.used >> st & 1 && (s->va[st] != d->vbuf[st].address || s->vs[st] != d->vbuf[st].size)) return 0;
    return 1;
}
// g_w against snapshot s: 2 = the same but for one vertex uniform write and one pixel uniform write moved by the same amount (*wv, *wp, *delta); 0 = otherwise.
// With want_v / want_p given (a run's moved writes) only those may differ
static int inst_cmp(const isnap *s, uint32_t *wv, uint32_t *wp, int64_t *delta, int fixed) {
    if (g_w.n != s->nw) return 0;
    int nd = 0; uint32_t m[2] = {0, 0};
    for (uint32_t i = 0; i < g_w.n; i++) {
        const VkWriteDescriptorSet *w = &g_w.w[i]; const ikw *k = &s->w[i];
        if ((w->dstBinding | w->dstArrayElement << 16) != k->binding || w->descriptorType != k->type) return 0;
        uint64_t a, b, c;
        if (w->pBufferInfo) { a = (uint64_t)w->pBufferInfo->buffer; b = w->pBufferInfo->offset; c = w->pBufferInfo->range; }
        else if (w->pImageInfo) { a = (uint64_t)w->pImageInfo->sampler; b = (uint64_t)w->pImageInfo->imageView; c = w->pImageInfo->imageLayout; }
        else { a = w->pTexelBufferView ? (uint64_t)*w->pTexelBufferView : 0; b = c = 0; }
        if (a == k->a && b == k->b && c == k->c) continue;
        if (w->descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || a != k->a || c != k->c || nd == 2) return 0;
        m[nd++] = i;
    }
    if (nd == 0 && fixed) { *delta = 0; return 2; }   // the run's base again
    if (nd != 2) return 0;
    uint32_t v = m[0], f = m[1];
    if (g_w.w[v].dstBinding >= DMSH_VK_STAGE_BINDINGS || g_w.w[f].dstBinding < DMSH_VK_STAGE_FS * DMSH_VK_STAGE_BINDINGS || g_w.w[f].dstBinding >= (DMSH_VK_STAGE_FS + 1) * DMSH_VK_STAGE_BINDINGS) return 0;
    int64_t dv = (int64_t)g_w.bi[v].offset - (int64_t)s->w[v].b, dp = (int64_t)g_w.bi[f].offset - (int64_t)s->w[f].b;
    if (dv != dp) return 0;
    if (fixed && (v != *wv || f != *wp)) return 0;
    *wv = v; *wp = f; *delta = dv; return 2;
}
// The instanced variant of shader s with the block at binding moved (NULL = none: the rewrite refused it)
static vka_shader *inst_variant_make(vka_shader *s, uint32_t binding);
// The frame path and the prewarm threads (instanced variants in the prewarm list: vka_inst_variant) share the cache, so one variant is made once
static pthread_mutex_t g_ivmu = PTHREAD_MUTEX_INITIALIZER;
static vka_shader *inst_variant(vka_shader *s, uint32_t binding) { pthread_mutex_lock(&g_ivmu); vka_shader *v = inst_variant_make(s, binding); pthread_mutex_unlock(&g_ivmu); return v; }
vka_shader *vka_inst_variant(vka_shader *s, uint32_t binding) { return VKA_ENV("DM_VK_INSTANCE", 0) && inst_device_ok() ? inst_variant(s, binding) : NULL; }
static vka_shader *inst_variant_make(vka_shader *s, uint32_t binding) {
    static struct { uint64_t key; uint32_t binding; vka_shader *v; } cache[128]; static int ncache;
    for (int i = 0; i < ncache; i++) if (cache[i].key == s->key && cache[i].binding == binding) return cache[i].v;
    if (ncache == 128) return NULL;
    vka_shader *v = NULL;
    {   // made from the library's SPIR-V (vka_spv_instance)
        VkShaderModule m = vka_shader_inst_module(s, binding, 30);
        if (m && (v = calloc(1, sizeof *v))) {
            *v = *s; memset(v->mods, 0, sizeof v->mods); v->mods[DMSH_VK_MOD_BASE] = m; v->vin = v->fout = NULL; v->gs_claim = VK_NULL_HANDLE; v->key = s->key ^ VKA_INST_KEY_XOR; v->inst_bind = binding + 1;
            static _Atomic int nm; if (atomic_fetch_add(&nm, 1) < 32) VLOG("instanced runs: variant of %016llx (binding %u) made", (unsigned long long)s->key, binding);
        } else if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
    }
    cache[ncache].key = s->key; cache[ncache].binding = binding; cache[ncache++].v = v;
    return v;
}
static void inst_close(void) { RUN.open = 0; }
void vka_draw_run_break(void) { inst_close(); }
static void inst_reset(void) { RUN.open = 0; g_ia.valid = 0; }
void inst_reset_on_ub(void) { inst_reset(); }
// A draw that joins the open run without its walk: nothing but the run's two uniform slots was bound since the run's last draw, nothing was recorded, the same
// draw record, targets and scissor; the slots moved by one amount inside the windows. Every other draw takes the full path (which may still join)
// Compare only the bindings and views that are present. p_set_rt has padding around pointers.
static int rt_equal(const p_set_rt *a, const p_set_rt *b) {
    if (a->n != b->n || a->depth != b->depth || a->has_dview != b->has_dview) return 0;
    if (a->has_dview && memcmp(&a->dview, &b->dview, sizeof a->dview)) return 0;
    for (int i = 0; i < a->n && i < 8; i++) {
        if (a->color[i] != b->color[i] || a->has_cview[i] != b->has_cview[i]) return 0;
        if (a->has_cview[i] && memcmp(&a->cview[i], &b->cview[i], sizeof a->cview[i])) return 0;
    }
    return 1;
}
static int inst_fast(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw_idx *di) {
    if (d->bind_gen != RUN.gen) return 0;
    if (RUN.n >= INST_CAP) return 0;
    if (vka_enc_total() != RUN.mark) return 0;
    if (di->ind || di->mdi_cnt || di->ibuf != RUN.ibuf || di->count != (int32_t)RUN.base.cnt || di->base_vertex != RUN.base.bv || di->itype != RUN.itype || di->prim != RUN.prim
        || di->instances > 1 || di->base_instance || d->b.base_instance) return 0;
    for (int st = 0; st < VKA_NSTAGE; st++) { uint32_t allow = st == 0 ? 1u << RUN.iv : st == 1 ? 1u << RUN.ip : 0; /* NVN stages: 0 vertex, 1 fragment */ if (d->ubo_dirty[st] & ~allow) return 0; }
    if (has_rt != RUN.has_rt || (has_rt && !rt_equal(rt, &RUN.rt)) || has_sc != RUN.has_sc || (has_sc && memcmp(sc, &RUN.sc, sizeof *sc))) return 0;
    vka_range v = d->b.ubo[0][RUN.iv], f = d->b.ubo[1][RUN.ip];
    int64_t dv = (int64_t)v.addr - (int64_t)RUN.uv.addr, dp = (int64_t)f.addr - (int64_t)RUN.up.addr;
    if (dv != dp || dv < 0 || (dv & 15) || v.size != RUN.uv.size || f.size != RUN.up.size) return 0;
    if ((uint64_t)dv + RUN.base.w[RUN.wv].c > RUN.win_v || (uint64_t)dv + RUN.base.w[RUN.wp].c > RUN.win_p) return 0;
    RUN.table[RUN.n++] = (uint32_t)(dv / 16); RUN.args[1] = RUN.n;
    memset(d->ubo_dirty, 0, sizeof d->ubo_dirty);
    g_inst_joined++; g_inst_fast++; g_draws++;
    return 1;
}
// After a run's first draw or a full-path join: what inst_fast compares against
static void inst_fast_arm(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw_idx *di, int first) {
    if (first) {
        RUN.fast = 0; RUN.iv = RUN.ip = -1;
        for (int i = 0; i < 16; i++) { if (RUN.iv < 0 && d->b.ubo[0][i].addr == g_w.ad[RUN.wv]) RUN.iv = i; if (RUN.ip < 0 && d->b.ubo[1][i].addr == g_w.ad[RUN.wp]) RUN.ip = i; }
        if (RUN.iv < 0 || RUN.ip < 0 || !g_w.ad[RUN.wv] || !g_w.ad[RUN.wp]) {
            static int n; if (n++ < 3) { char b[600]; size_t o = 0; for (int i = 0; i < 16; i++) o += (size_t)snprintf(b + o, sizeof b - o, " %llx/%llx", (unsigned long long)d->b.ubo[0][i].addr, (unsigned long long)d->b.ubo[1][i].addr);
                VLOG("fast join not armed: moved addresses %llx %llx (writes %u %u), slots vs/fs:%s", (unsigned long long)g_w.ad[RUN.wv], (unsigned long long)g_w.ad[RUN.wp], RUN.wv, RUN.wp, b); }
            return; }
        RUN.uv = d->b.ubo[0][RUN.iv]; RUN.up = d->b.ubo[1][RUN.ip];
        RUN.ibuf = di->ibuf; RUN.prim = di->prim; RUN.itype = di->itype;
        RUN.has_rt = has_rt; if (has_rt) RUN.rt = *rt; RUN.has_sc = has_sc; if (has_sc) RUN.sc = *sc;
        RUN.fast = VKA_ENV("DM_VK_INSTANCE_FAST", 1) != 0;
    }
    RUN.gen = d->bind_gen; memset(d->ubo_dirty, 0, sizeof d->ubo_dirty);
}
// The index buffer of a direct indexed draw as the draw would bind it; 0 = not one a run can take
static int inst_ib(const p_draw_idx *di, VkBuffer *ib, VkDeviceSize *io, VkIndexType *it) {
    *it = di->itype == 0 ? VK_INDEX_TYPE_UINT8 : di->itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    size_t isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
    if (*it == VK_INDEX_TYPE_UINT8 && !V.idx8) return 0;
    return di->count > 0 && vka_gpu_addr(di->ibuf, isz * (uint64_t)di->count, ib, io) && !(*io % isz);
}
typedef struct { uint64_t pt[9], ps[6], n, tot; } dprof;
static void dprof_take(dprof *last, dprof *d) {   // the timed draws since the reader's last reading
    dprof c; memcpy(c.pt, g_pt, sizeof c.pt); memcpy(c.ps, g_ps, sizeof c.ps); c.n = g_pt_n; c.tot = g_pt_tot;
    for (int i = 0; i < 9; i++) d->pt[i] = c.pt[i] - last->pt[i];
    for (int i = 0; i < 6; i++) d->ps[i] = c.ps[i] - last->ps[i];
    d->n = c.n - last->n; d->tot = c.tot - last->tot; *last = c;
}
static double tick_us(void) { uint64_t f; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f)); return 1e6 / (double)f; }
void vka_draw_trace(vka_record_cost *cost) {
    if (g_cost) {
        double ns = tick_us() * 1000.0;
        g_cost->walk *= ns;
        g_cost->writes *= ns;
        g_cost->variant = g_replay_variant;
        g_cost->vs_write *= ns;
        g_cost->fs_write *= ns;
        g_cost->drv_write *= ns;
        g_cost->compare *= ns;
        g_cost->sets *= ns;
        g_cost->pipeline *= ns;
    }
    g_cost = cost;
}
static const char *g_pt_nm[8] = {"resolve", "layout", "images+pass+key", "vertex input", "pipeline", "sets", "vertex buffers+dynamic", "draw"};
void vka_draw_prof(char *b, size_t n, double draws) {
    static dprof last; dprof d; dprof_take(&last, &d);
    if (!g_prof_all || draws <= 0 || !d.n) { if (n) b[0] = 0; return; }
    double us = tick_us() / (double)d.n;
    const char **nm = g_pt_nm;
    size_t o = 0; for (int i = 0; i < 8 && o < n; i++) o += snprintf(b + o, n - o, "%s%s %.2f", i ? ", " : "", nm[i], d.pt[i] * us);
    if (o < n) o += snprintf(b + o, n - o, "; pushes %.0f%% skipped as the last one", g_pd_skip + g_pd_push ? 100.0 * g_pd_skip / (double)(g_pd_skip + g_pd_push) : 0.0);
    g_pd_skip = g_pd_push = 0;
    if (o < n) o += snprintf(b + o, n - o, "; sets: walk %.2f, writes %.2f (driver segments %.2f, %.1f images %.2f), push %.2f", d.ps[0] * us, d.ps[1] * us, d.ps[3] * us, d.ps[5] / (double)d.n, d.ps[4] * us, d.ps[2] * us);
    if (g_inst_on && o < n) o += snprintf(b + o, n - o, "; instanced runs %llu (%.1f draws joined each, %.0f%% of them without the walk), %llu fell back to single draws",
                                          (unsigned long long)g_inst_runs, g_inst_runs ? (double)g_inst_joined / (double)g_inst_runs : 0.0,
                                          g_inst_joined ? 100.0 * (double)g_inst_fast / (double)g_inst_joined : 0.0, (unsigned long long)g_inst_falls);
    g_inst_runs = g_inst_joined = g_inst_fast = g_inst_falls = 0;
}
// The pace line's view of the draw path (vka_perf.c pace_tick, on the recording thread): the timed draws' mean per draw (us) and by phase, and the shortcuts' shares.
// *draw_us: the mean whole time of a draw (0: none timed)
void vka_draw_pace(char *b, size_t n, double *draw_us) {
    static dprof last; static uint64_t vk0, vb0, vk1, vb1, dh0, dm0, ds0;
    dprof d; dprof_take(&last, &d);
    uint64_t vk = g_vin_kept - vk0, vb = g_vin_built - vb0, bk = g_vb_kept - vk1, bb = g_vb_bound - vb1, dh = g_dm_hit - dh0, dm = g_dm_miss - dm0, ds = g_dm_stamp - ds0;
    vk0 = g_vin_kept; vb0 = g_vin_built; vk1 = g_vb_kept; vb1 = g_vb_bound; dh0 = g_dm_hit; dm0 = g_dm_miss; ds0 = g_dm_stamp;
    *draw_us = 0; if (n) b[0] = 0;
    size_t o = 0;
    if (d.n) {
        double us = tick_us() / (double)d.n; *draw_us = d.tot * us;
        o += (size_t)snprintf(b + o, n - o, "draw path %.2f us a draw (1 in %d timed:", d.tot * us, g_prof_all ? 1 : g_prof_every);
        for (int i = 0; i < 8 && o < n; i++) o += (size_t)snprintf(b + o, n - o, " %s %.2f%s", g_pt_nm[i], d.pt[i] * us, i < 7 ? "," : "");
        if (o < n) o += (size_t)snprintf(b + o, n - o, "; sets: walk %.2f, writes %.2f (%.1f images %.2f, driver segments %.2f), push %.2f)", d.ps[0] * us, d.ps[1] * us, d.ps[5] / (double)d.n, d.ps[4] * us, d.ps[3] * us, d.ps[2] * us);
        static uint64_t dr0_; uint64_t ndr_ = g_draws - dr0_; dr0_ = g_draws;
        static unsigned long long rs0_, rl0_, rc0_, rf0_, ro0_, rn0_; unsigned long long rs_, rl_, rc_, rf_, ro_, rn_; int ngw_;   // the fast path's hit rate since the last reading (vka_tex_gw_stats)
        vka_tex_gw_stats(&rs_, &rl_, &rc_, &rf_, &ngw_); vka_tex_gw_stats2(&ro_, &rn_);
        unsigned long long drs_ = rs_ - rs0_, drl_ = rl_ - rl0_, drc_ = rc_ - rc0_, drtot_ = drs_ + drl_ + drc_;
        if (o < n) o += (size_t)snprintf(b + o, n - o, "; gw reads: %.1f a draw (%.0f%% without the lock and the scan, %.1f tries fell back, %d pending writes at most; of the rest %.0f%% overlapped a pending write)",
                                          ndr_ ? (double)drtot_ / (double)ndr_ : 0.0,
                                          drtot_ ? 100.0 * (double)drs_ / (double)drtot_ : 0.0,
                                          ndr_ ? (double)(rf_ - rf0_) / (double)ndr_ : 0.0, ngw_,
                                          ro_ + rn_ > ro0_ + rn0_ ? 100.0 * (double)(ro_ - ro0_) / (double)(ro_ + rn_ - ro0_ - rn0_) : 0.0);
        rs0_ = rs_; rl0_ = rl_; rc0_ = rc_; rf0_ = rf_; ro0_ = ro_; rn0_ = rn_;
    }
    if (o < n) o += (size_t)snprintf(b + o, n - o, "%svertex input kept %.0f %% (DM_VK_VIN_SKIP), vertex buffers kept %.0f %%, driver segments %.0f %% by their inputs (DM_VK_DRV_STAMP) of %.0f %% bound again",
                                      o ? "; " : "", vk + vb ? 100.0 * vk / (double)(vk + vb) : 0.0, bk + bb ? 100.0 * bk / (double)(bk + bb) : 0.0, dh ? 100.0 * ds / (double)dh : 0.0, dh + dm ? 100.0 * dh / (double)(dh + dm) : 0.0);
}
#include "vka_memu_draw.inc"
static void draw_body(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di);
// A draw, timed when it is DM_VK_PROF's (every draw) or the pace line's sample (one in DM_VK_PACE_PROF, default 16: ten counter reads in a timed draw, none in the others)
// DM_VK_SHADER_STATS=1 (live): draws and vertices per vertex / pixel / geometry shader triple, the top ones logged every 2 s as per-second rates ("shader stats"),
// to find which shaders a slow scene spends its GPU time on. Joined draws of an instanced run (the fast path) count under the run's shaders.
// DM_VK_SKIP_FS=<fragment key>[,...] (live, up to 8): drops all draws of those pixel shaders, to measure their GPU cost; the picture is wrong
typedef struct { uint64_t vs, fs, gs; double draws, verts, joined, ind, inst; } ss_ent;
static ss_ent g_ss[4096]; static int g_ss_n, g_ss_last = -1; static uint64_t g_ss_t0, g_ss_tick;
static uint64_t ss_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static int ss_cmp(const void *a, const void *b) { double x = ((const ss_ent *)a)->verts, y = ((const ss_ent *)b)->verts; return x < y ? 1 : x > y ? -1 : 0; }
static void ss_dump(void) {
    double sec = (double)(ss_now() - g_ss_t0) / 1e9, tv = 0, td = 0; if (sec <= 0) return;
    static ss_ent tmp[4096]; int n = 0;
    for (int i = 0; i < 4096; i++) if (g_ss[i].vs) { tmp[n++] = g_ss[i]; tv += g_ss[i].verts; td += g_ss[i].draws; }
    qsort(tmp, (size_t)n, sizeof *tmp, ss_cmp);
    VLOG("shader stats: %d shader sets, %.0f draws/s, %.1f M vertices/s; top by vertices (draws/s, M vertices/s, vertices a draw, joined runs %%, indirect %%, instances a draw):", n, td / sec, tv / sec / 1e6);
    for (int i = 0; i < n && i < 14; i++) {
        ss_ent *e = &tmp[i];
        VLOG("shader stats: vs %016llx fs %016llx%s: %.0f, %.2f, %.0f, %.0f%%, %.0f%%, %.1f", (unsigned long long)e->vs, (unsigned long long)e->fs, e->gs ? " +gs" : "",
             e->draws / sec, e->verts / sec / 1e6, e->draws ? e->verts / e->draws : 0, e->draws ? 100 * e->joined / e->draws : 0,
             e->draws ? 100 * e->ind / e->draws : 0, e->draws ? e->inst / e->draws : 0);
        if (e->gs) VLOG("shader stats:   (geometry shader %016llx)", (unsigned long long)e->gs);
    }
    memset(g_ss, 0, sizeof g_ss); g_ss_n = 0; g_ss_last = -1; g_ss_t0 = ss_now();
}
static int ss_slot(uint64_t vs, uint64_t fs, uint64_t gs) {
    uint64_t h = (vs * 0x9E3779B97F4A7C15ull) ^ (fs * 0xC2B2AE3D27D4EB4Full) ^ gs; unsigned i = (unsigned)(h >> 52) & 4095;
    for (int k = 0; k < 4096; k++, i = (i + 1) & 4095) {
        if (!g_ss[i].vs) { if (g_ss_n > 3500) return -1; g_ss[i].vs = vs; g_ss[i].fs = fs; g_ss[i].gs = gs; g_ss_n++; return (int)i; }
        if (g_ss[i].vs == vs && g_ss[i].fs == fs && g_ss[i].gs == gs) return (int)i;
    }
    return -1;
}
static void ss_tick(void) { if (!g_ss_t0) g_ss_t0 = ss_now(); if (!(++g_ss_tick & 4095) && ss_now() - g_ss_t0 > 2000000000ull) ss_dump(); }
static int skip_fs(uint64_t fs) {
    static _Thread_local uint32_t gen = ~0u; static _Thread_local uint64_t keys[8]; static _Thread_local int nk;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != gen) { gen = g; nk = 0; const char *e = VKA_ENV_STR("DM_VK_SKIP_FS"); while (e && *e && nk < 8) { char *end; uint64_t k = strtoull(e, &end, 16); if (end == e) break; keys[nk++] = k; e = *end ? end + 1 : end; } }
    for (int i = 0; i < nk; i++) if (keys[i] == fs) return 1;
    return 0;
}
// DM_VK_BIND_LOG=<hex key>[,…] (live): whether a or b (0: none) is one of its keys. The keys are parsed when a switch changes (vka_env_gen, as skip_fs), not read
// with getenv at every draw and dispatch: that walk of the environment was 5.6 % of the replay thread's CPU in a game of ~4,000 draws a frame with the switch unset
static int bind_log_hit(uint64_t a, uint64_t b) {
    static _Thread_local uint32_t gen = ~0u; static _Thread_local uint64_t keys[64]; static _Thread_local int nk;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != gen) { gen = g; nk = 0; for (const char *q = VKA_ENV_STR("DM_VK_BIND_LOG"); q && *q && nk < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; keys[nk++] = k; q = *e == ',' ? e + 1 : e; } }
    for (int i = 0; i < nk; i++) if ((a && keys[i] == a) || (b && keys[i] == b)) return 1;
    return nk ? 0 : -1;  // no filter, trace volumes and scalar textures
}

// Compare registered volume and scalar textures across consecutive replay
// frames. A descriptor can be rebound without changing its texture ID.
// Include all texture shapes for explicitly selected stages.
static void trace_bindings(vka_shader *const *sh, int compute, int selected) {
    int count = VKA_ENV("DM_VK_BIND_FRAMES", 0);
    if (count <= 0) return;
    uint64_t frame = vka_exec_frame();
    int from = VKA_ENV("DM_VK_BIND_FROM", 0);
    if (from < 0 || frame < (uint64_t)from || frame - from >= (uint64_t)count) return;
    typedef struct { uint64_t key, serial; int stage, binding, elem, tid, what; } observation;
    static observation seen[128];
    static uint64_t last = UINT64_MAX;
    static unsigned n;
    if (frame != last) {
        last = frame;
        n = 0;
        VLOG("texture trace frame %llu", (unsigned long long)frame);
    }
    if (!selected || n > 128) return;
    for (int st = compute ? 5 : 0; st < (compute ? 6 : VKA_NSTAGE); st++) {
        if (!sh[st]) continue;
        for (int i = 0; i < g_wk.n[st]; i++) {
            const vka_res *x = &g_wk.r[st][i];
            if (x->what != VKA_R_TEX && x->what != VKA_R_IMG) continue;
            uint32_t shape[3] = {0};
            int all = selected > 0 || (x->dim & DMSH_VK_DIM_MASK) == 2;
            uint64_t serial = vka_tex_trace_id(x->tid, all, shape);
            if (!serial && !all) continue;
            observation obs = {sh[st]->key, serial, st, x->binding, x->elem, x->tid, x->what};
            unsigned j = 0;
            for (; j < n; j++) {
                const observation *v = &seen[j];
                if (v->key == obs.key && v->serial == serial && v->stage == st && v->binding == obs.binding &&
                    v->elem == obs.elem && v->tid == obs.tid && v->what == obs.what) break;
            }
            if (j < n) continue;
            if (n == 128) {
                VLOG("texture trace frame %llu truncated", (unsigned long long)frame);
                n++;
                return;
            }
            seen[n++] = obs;
            VLOG("texture trace frame %llu stage %d shader %016llx binding %u[%u] %s tid %d serial %llu %ux%ux%u",
                 (unsigned long long)frame, st, (unsigned long long)obs.key, x->binding, x->elem,
                 x->what == VKA_R_IMG ? "storage" : "sampled", x->tid, (unsigned long long)serial, shape[0], shape[1], shape[2]);
        }
    }
}

// DM_VK_BISECT=<stage>:<mask hex>:<value hex> (live): drops the draws (stages 0-4) or dispatches (stage 5) whose shader of that stage has
// key & mask == value; a draw without a shader in that stage is kept, and so is one with a geometry shader unless the stage is 2. To find a shader by halving: mask 0 drops every draw that has the stage at all
static int bisect_drop(vka_shader *const *sh) {
    static _Thread_local uint32_t gen = ~0u; static _Thread_local int stage = -1; static _Thread_local uint64_t mask, val; static _Atomic unsigned long long n;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != gen) { gen = g; stage = -1; const char *e = VKA_ENV_STR("DM_VK_BISECT"); unsigned long long m = 0, v = 0; int st = -1;
        if (e && sscanf(e, "%d:%llx:%llx", &st, &m, &v) == 3 && st >= 0 && st < VKA_NSTAGE) { stage = st; mask = m; val = v; VLOG("bisect: dropping stage %d shaders with key & %llx == %llx", st, m, v); } }
    if (stage < 0 || !sh[stage]) return 0;
    uint64_t key = sh[stage]->key;
    if ((key & mask) != val) return 0;
    if (stage != 2 && stage < 5 && sh[2]) return 0;   // a draw with a geometry shader is dropped only by a geometry stage bisect
    if (atomic_fetch_add(&n, 1) % 100000 == 0) VLOG("bisect: dropped %llu so far (last %016llx)", (unsigned long long)n + 1, (unsigned long long)key);
    return 1;
}

// DM_VK_IND_PEEK=1 (diagnostic, live): each indirect draw's arguments as guest memory holds them while the draw is recorded (what the GPU wrote last: the previous frame's
// values for arguments the game's compute writes every frame), with the draw's shaders. The first DM_VK_IND_PEEK_LINES (200) lines, and up to 200 more for arguments that
// would draw more than 50 M vertices or 1 M instances (a GPU timeout: Orbitals' first gameplay frames, "gpu timeout" in the kernel log, no shader of its own to blame)
// =2: such a draw is also skipped (returns 1), to tell whether those draws are what the GPU times out on
// =4: what the GPU reads instead of what the CPU sees while recording: each render pass begins a part of its own (vka_part_split), the indirect draws of a part are queued
// here, and before the part goes to the GPU the earlier parts are waited for and the arguments read (vka_ind_check, from vka_exec.c): those that would draw more than
// 50 M vertices or 1 M instances are logged and their instance count set to 0, to show which draws time the GPU out and what they read (slow: a wait for each such part)
// The dispatches' writable storage buffers and buffer textures are kept in a ring (ind_note_dispatch), so a line can name the last ones whose bindings cover the arguments
enum { INDQ = 4096, INDW = 8192 };
static struct { uint64_t a, vs, ps; uint8_t indexed; } g_indq[INDQ]; static int g_nindq;   // (the replay thread)
// With each entry the dispatch's buffer textures (read or written: their IDs), so the line can show what the writer read (ind_inputs)
static struct { uint64_t key, lo, hi, frame; int tid[8]; } g_indw[INDW]; static unsigned g_nindw;
int vka_ind_split(void) { return VKA_ENV("DM_VK_IND_PEEK", 0) == 4; }
static void ind_note_dispatch(uint64_t key, const vka_res *r, int n) {
    if (!vka_ind_split()) return;
    uint64_t vka_frame(void);
    int tids[8] = {0}, nt = 0;
    for (int i = 0; i < n && nt < 8; i++) if ((r[i].what == VKA_R_TEX || r[i].what == VKA_R_TBUF || r[i].what == VKA_R_IMG) && r[i].tid && vka_tex_id_is_buffer(r[i].tid)) tids[nt++] = r[i].tid;
    for (int i = 0; i < n; i++) {
        uint64_t lo = 0, hi = 0;
        if (!(r[i].flags & DMSH_VK_BF_RW)) continue;
        if (r[i].what == VKA_R_BUF) { lo = r[i].addr; hi = lo + (r[i].size ? r[i].size : 0x10000); }
        else if ((r[i].what == VKA_R_TBUF || r[i].what == VKA_R_IMG) && r[i].tid) { uint32_t el; int fm; if (!vka_tex_id_buffer(r[i].tid, &lo, &el, &fm)) continue; hi = lo + (uint64_t)el * 16; }
        else continue;
        unsigned k = g_nindw++ % INDW; g_indw[k].key = key; g_indw[k].lo = lo; g_indw[k].hi = hi; g_indw[k].frame = vka_frame(); memcpy(g_indw[k].tid, tids, sizeof tids);
    }
}
// The buffer textures of the last dispatch that may have written a: each one's address, its words when it has at most 40, else those over 1,000,000 (at most 8, with their
// index), as the memory holds them now (the GPU work before is done)
static void ind_inputs(uint64_t a) {
    unsigned have = g_nindw < INDW ? g_nindw : INDW;
    for (unsigned j = 1; j <= have; j++) {
        unsigned k = (g_nindw - j) % INDW;
        if (a < g_indw[k].lo || a >= g_indw[k].hi) continue;
        for (int t = 0; t < 8 && g_indw[k].tid[t]; t++) {
            uint64_t ba; uint32_t el; int fm; if (!vka_tex_id_buffer(g_indw[k].tid[t], &ba, &el, &fm)) continue;
            const volatile uint32_t *w = (const volatile uint32_t *)(uintptr_t)ba; char o[700]; size_t u = 0; int m = 0;
            for (uint32_t e = 0; e < el && u < sizeof o - 40; e++) {
                uint32_t v = w[e];
                if (el <= 80) u += (size_t)snprintf(o + u, sizeof o - u, "%s%x", e ? " " : "", v);
                else if (v && m++ < 24) u += (size_t)snprintf(o + u, sizeof o - u, "%s[%u] %x", m > 1 ? ", " : "", e, v);
            }
            if (!u) snprintf(o, sizeof o, "all zero");
            VRED("ind check: its writer %016llx's buffer texture ID %d at %#llx, %u elements, format %#x: %s", (unsigned long long)g_indw[k].key, g_indw[k].tid[t], (unsigned long long)ba, el, fm, o);
        }
        return;
    }
}
static void ind_writers(uint64_t a, char *o, size_t n) {
    size_t u = 0; int m = 0; o[0] = 0;
    unsigned have = g_nindw < INDW ? g_nindw : INDW;
    for (unsigned j = 1; j <= have && m < 4; j++) {
        unsigned k = (g_nindw - j) % INDW;
        if (a < g_indw[k].lo || a >= g_indw[k].hi) continue;
        u += (size_t)snprintf(o + u, u < n ? n - u : 0, "%s%016llx (frame %llu, %#llx+%#llx)", m ? ", " : "", (unsigned long long)g_indw[k].key, (unsigned long long)g_indw[k].frame,
                              (unsigned long long)g_indw[k].lo, (unsigned long long)(g_indw[k].hi - g_indw[k].lo));
        if (u >= n) break;
        m++;
    }
    if (!m) snprintf(o, n, "none of the last %u writable bindings of dispatches covers it", have);
}
void vka_ind_check(void) {
    if (!g_nindq) return;
    vka_enc_sync(); vka_queue_idle();   // the parts before this one, done: compute does not run inside a pass, so the arguments are what the GPU will read
    static _Atomic int lines; uint64_t vka_frame(void);
    for (int i = 0; i < g_nindq; i++) {
        volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)g_indq[i].a; uint32_t cnt = w[0], inst = w[1];
        if (!((uint64_t)cnt * inst > 50000000ull || inst > 1000000u)) continue;
        if (atomic_fetch_add(&lines, 1) < 200) {
            char wr[400]; ind_writers(g_indq[i].a, wr, sizeof wr);
            VRED("ind check: frame %llu %s indirect at %#llx: count %u instances %u first %u %u, as the GPU will read it; vs %016llx ps %016llx: instance count set to 0; "
                 "words before it %08x %08x %08x %08x %08x; dispatches that may have written it, last first: %s",
                 (unsigned long long)vka_frame(), g_indq[i].indexed ? "indexed" : "plain", (unsigned long long)g_indq[i].a, cnt, inst, w[2], w[3],
                 (unsigned long long)g_indq[i].vs, (unsigned long long)g_indq[i].ps, w[-5], w[-4], w[-3], w[-2], w[-1], wr);
            if (atomic_load(&lines) <= 6) ind_inputs(g_indq[i].a);
        }
        w[1] = 0;
    }
    g_nindq = 0;
}
static int ind_peek(vka_shader *const *sh, uint64_t ind, uint64_t mdi, uint32_t mdi_n, uint32_t mdi_st, int indexed) {
    int mode = (int)VKA_ENV("DM_VK_IND_PEEK", 0);
    if (!mode || !ind) return 0;
    if (mode == 4) { if (g_nindq < INDQ) g_indq[g_nindq++] = (typeof(g_indq[0])){ind, sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0, (uint8_t)indexed}; return 0; }
    static _Atomic int lines, big_lines;
    const volatile uint32_t *w = (const volatile uint32_t *)(uintptr_t)ind;
    uint32_t cnt = w[0], inst = w[1], n = mdi_n && mdi ? *(const volatile uint32_t *)(uintptr_t)mdi : 1;
    int big = (uint64_t)cnt * inst > 50000000ull || inst > 1000000u || (mdi_n && n > mdi_n);
    if (big && mode == 3) { void vka_capture_trigger(void); vka_capture_trigger(); }   // =3: an @seconds DM_NVN_CAPTURE takes the next frame (vka_capture.c)
    if (big ? atomic_fetch_add(&big_lines, 1) < 200 : atomic_fetch_add(&lines, 1) < VKA_ENV("DM_VK_IND_PEEK_LINES", 200)) {
        uint64_t vka_frame(void);
        VLOG("%sind peek: frame %llu %s indirect at %#llx: count %u instances %u first %u %u (records %u of at most %u, stride %u); vs %016llx ps %016llx%s", big ? "[RED] " : "",
             (unsigned long long)vka_frame(), indexed ? "indexed" : "plain", (unsigned long long)ind, cnt, inst, w[2], w[3], n, mdi_n, mdi_st,
             (unsigned long long)(sh[0] ? sh[0]->key : 0), (unsigned long long)(sh[1] ? sh[1]->key : 0), big && mode == 2 ? " (skipped: DM_VK_IND_PEEK=2)" : "");
    }
    return big && mode == 2;
}
// A rasterizer-discard vertex shader can write positions through raw addresses
// in its uniforms. With no module yet there is no reflection for those stores.
// Snapshot the possible destinations at the missed draw, before updates reuse
// the uniforms. Only an exact address and vertex count identify a dependency.
static rt_inputs rt_missing;

static void rt_vertex_outputs(const vka_dstate *d, unsigned count, int missed) {
    if (!missed) {
        size_t k = 0;
        while (k < rt_missing.n && rt_missing.entries[k].count != count) k++;
        if (k == rt_missing.n) return;
    }
    static uint32_t words[65536 / 4];   // one NVN uniform buffer, replay thread only
    for (unsigned i = 0; i < 16; ++i) {
        vka_range u = d->b.ubo[0][i];
        size_t bytes = u.size < sizeof words ? u.size : sizeof words;
        if (!u.addr || bytes < 8 || !rd_cb(NULL, u.addr, words, bytes)) continue;
        for (size_t j = 0; j + 2 <= bytes / 4; ++j) {
            uint64_t address;
            memcpy(&address, words + j, sizeof address);
            if (!address || (address & 1) || !vka_addr(address, 1, NULL, NULL, NULL)) continue;
            rt_note_input(&rt_missing, address, count, missed);
        }
    }
}

int vka_rt_missing_vertices(uint64_t address, unsigned count) {
    return rt_missing.failed || rt_find_input(&rt_missing, address, count) < rt_missing.n;
}

void vka_draw(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di) {
    static int tick;
    int producer = V.ray_query && d->rast_discard && dw && !dw->ind && dw->count > 0;
    uint64_t before = g_skipped;
    if (!g_prof_all && (g_prof_every <= 0 || ++tick < g_prof_every)) {
        draw_body(d, rt, has_rt, sc, has_sc, dw, di);
    } else {
        tick = 0; g_prof = 1; g_pt_ph = -1;
        uint64_t t0 = cntvct();
        draw_body(d, rt, has_rt, sc, has_sc, dw, di);
        g_pt_tot += cntvct() - t0; g_pt_n++; g_prof = g_prof_all;
    }
    if (producer && (before != g_skipped || rt_missing.n)) rt_vertex_outputs(d, dw->count, before != g_skipped);
}
// Lower vegetation detail removes only the profile's reviewed mesh draws.
static int vegetation_cut(const vka_dstate *d, vka_shader *const *sh) {
    if (!DM_GAME_NMESH_VEGETATION_CUT || VKA_ENV("DM_VK_VEGETATION", 1) || d->tf_on) return 0;
#ifdef DM_GAME_CATALOG
    static const uint64_t keys_all[][DM_WIDTH_MESH_VEGETATION_CUT] = DM_GAME_MESH_VEGETATION_CUT;
    __auto_type keys = keys_all[DM_INDEX_MESH_VEGETATION_CUT];
#else
    static const uint64_t keys[] = DM_GAME_MESH_VEGETATION_CUT;
#endif

    unsigned i = 0;
    while (i < DM_GAME_NMESH_VEGETATION_CUT && keys[i] != sh[7]->key) i++;
    if (i == DM_GAME_NMESH_VEGETATION_CUT) return 0;
    for (int stage = 0; stage < VKA_NSTAGE; stage++) {
        const vka_shader *shader = sh[stage];
        if (!shader) continue;
        for (unsigned j = 0; j < shader->e->bind_count; j++) {
            const dmsh_vk_bind *binding = &shader->b[j];
            if ((binding->flags & (DMSH_VK_BF_RW | DMSH_VK_BF_ATOMIC | DMSH_VK_BF_NOSLOT)) ||
                binding->kind == DMSH_VK_KIND_GMEM_LOG || binding->kind == DMSH_VK_KIND_UNKNOWN)
                return 0;
        }
    }
    static uint64_t omitted;
    if (++omitted == 1 || omitted % 4096 == 0)
        VLOG("lower vegetation detail: %llu mesh draws omitted", (unsigned long long)omitted);
    return 1;
}

// Profile mesh_prepass_cut (<prepass mesh shader key> <colour pass mesh shader key> [<map>] rows). A WORKAROUND for a driver fault, cause open (docs/reference/rendering.md
// "Depth-only mesh prepass drawn as spikes on Qualcomm's driver"): on Qualcomm's driver the depth-only prepass mesh draws of Ocarina of Time's foliage rasterize triangles
// with a corner at a position none of the draw's outputs holds (white spikes; an output dump shows the module computes and stores right), while the colour pass's own
// mesh modules draw the same instances right. The colour pass tests EQUAL against that prepass and has no alpha test of its own: the prepass's pixel shader cuts the
// foliage cards out (alpha against a material threshold), so the depth it writes is the cut-out shape. So a depth-only draw (depth test and write on, no colour channel
// written) of a listed prepass mesh shader is not drawn; what it was drawn with is kept (prepass_note). With a map, the colour pass's draw (its mesh shader, EQUAL) first
// draws that depth itself (prepass_draw): its own mesh module, the prepass's pixel shader with its inputs moved to where the colour mesh module writes the same values
// (vka_shader_remap), the prepass's pixel bindings and depth / stencil / rasterizer state, no colour written; then the colour draw as the game asked. The depth then has
// the cut-out foliage and the colour pass draws only there, as with a working prepass, but into the colour pass's depth target, after the objects drawn between the two
// passes. Without a map, or with no prepass draw kept from this frame or the one before, the colour draw tests LEQUAL instead (the old cut: whole cards, no foliage depth).
// A prepass draw is cut only into a depth image of the shape the pair's colour draws tested EQUAL against within the last few frames (g_pp_dep, vka_prepass.h: by
// shape, since the game initializes its scene depth texture anew each frame): a depth-only draw of the same mesh
// module elsewhere (a shadow map: Ocarina of Time's task-shaded foliage programs serve both) is drawn as the game asks, and so is the first one, before any colour draw
// was seen (its colour draw then keeps EQUAL). The rows come from dm/gfx/tools/mesh_prepass_pairs.py; a depth-only mesh draw followed by an EQUAL colour draw from the
// same indirect record that no row lists gets a [RED] line once per pair (prepass_unlisted), so a missing row shows in a log.
// On Qualcomm's driver (driverID) by default; DM_VK_MESH_PREPASS_SKIP=0 off, =1 on every driver; DM_VK_MESH_PREPASS_DEPTH=0 never the depth draw (the old cut)
typedef struct {
    int pair; uint64_t ind, frame, seq; vka_shader *fs;   // the prepass draw's pair, indirect record (0: direct), frame, order and pixel shader
    vka_range ubo[16], ssbo[16]; uint64_t tex[VKA_NTEX], samp[128], img[32], s_ssbo, s_tex;   // its pixel stage's bindings and their stamps
    int tex_base, samp_base;
    ds_st ds; uint32_t st_vmask[2], st_wmask[2], st_ref[2]; poly_st poly; p_poly_offset po; int depth_clamp; p_depth_bounds dbnd; color_st color; float alpha_ref; ms_st ms;
} prepass_snap;
static prepass_snap g_pps[32]; static uint64_t g_pps_seq;   // the prepass draws last seen, by pair and indirect record
static vka_shader *g_fs_sub;   // set while prepass_draw draws: the pixel shader in place of the bound one, and no mesh_cut
static int g_sub_drawn;        // prepass_draw's draw got as far as its draw command
static int g_pp_side;          // set while prepass_side draws: no mesh_cut
static void prepass_note(const vka_dstate *d, int i, uint64_t ind, vka_shader *fs) {
    uint64_t vka_frame(void);
    prepass_snap *s = &g_pps[0];
    for (int k = 0; k < 32; k++) { prepass_snap *t = &g_pps[k]; if (t->fs && t->pair == i && t->ind == ind) { s = t; break; } if (t->seq < s->seq) s = t; }   // its own slot, else the oldest
    s->pair = i; s->ind = ind; s->frame = vka_frame(); s->seq = ++g_pps_seq; s->fs = fs;
    memcpy(s->ubo, d->b.ubo[1], sizeof s->ubo); memcpy(s->ssbo, d->b.ssbo[1], sizeof s->ssbo); memcpy(s->tex, d->b.tex[1], sizeof s->tex);
    memcpy(s->samp, d->b.samp[1], sizeof s->samp); memcpy(s->img, d->b.img[1], sizeof s->img); s->s_ssbo = d->s_ssbo[1]; s->s_tex = d->s_tex[1];
    s->tex_base = d->b.tex_base; s->samp_base = d->b.samp_base;
    s->ds = d->ds; memcpy(s->st_vmask, d->st_vmask, sizeof s->st_vmask); memcpy(s->st_wmask, d->st_wmask, sizeof s->st_wmask); memcpy(s->st_ref, d->st_ref, sizeof s->st_ref);
    s->poly = d->poly; s->po = d->po; s->depth_clamp = d->depth_clamp; s->dbnd = d->dbnd; s->color = d->color; s->alpha_ref = d->alpha_ref; s->ms = d->ms;
}
// The prepass draw of pair i a colour draw takes its depth from: the one of its own indirect record (the game draws both passes of a batch from one record), else the
// pair's latest; from this frame or the one before. NULL: none
static const prepass_snap *prepass_find(int i, uint64_t ind) {
    uint64_t vka_frame(void), f = vka_frame();
    const prepass_snap *own = NULL, *any = NULL;
    for (int k = 0; k < 32; k++) {
        const prepass_snap *t = &g_pps[k];
        if (!t->fs || t->pair != i || f - t->frame > 1) continue;
        if (t->ind == ind && (!own || t->seq > own->seq)) own = t;
        if (!any || t->seq > any->seq) any = t;
    }
    return own ? own : any;
}
// The depth target's identity: its shape (vka_prepass.h; not its texture's Initialize serial, which Ocarina of Time renews every frame); 0: none
static uint64_t depth_id(const p_set_rt *rt, int has_rt) {
    if (!has_rt || !rt || !rt->depth) return 0;
    const tex_t *t = rt->depth; const view_t *v = rt->has_dview ? &rt->dview : NULL;
    return vkpp_depth_shape(v && v->set_format ? v->format : (uint32_t)t->d.format, t->d.width, t->d.height, t->d.depth, (uint32_t)t->d.samples, v && v->set_layers ? v->min_layer : 0);
}
// A depth-only draw: depth test and write on, no colour channel of a bound target written
static int depth_only(const vka_dstate *d, const p_set_rt *rt, int has_rt) {
    if (!d->ds.dt || !d->ds.dw) return 0;
    for (int c = 0; has_rt && rt && c < rt->n && c < 8; c++) if (rt->color[c] && (d->chmask.mask >> 4 * c & 0xf)) return 0;
    return 1;
}
// Pair i's colour draws: the depth images they tested EQUAL against and when; the frame its prepass draw was last cut (vka_prepass.h)
static vkpp_pair g_pp_dep[64];
// Diagnostic (prepass_unlisted): the depth-only mesh draws of the last frames, and the pairs already reported
static struct { uint64_t key, ind, dep, frame, fs; } g_dom[16]; static int g_dom_next;
static uint64_t g_unlisted[64][2]; static int g_unlisted_n;
static int prepass_listed(uint64_t prepass, uint64_t colour) {
#ifdef DM_GAME_CATALOG
    static const uint64_t cut_all[][DM_WIDTH_MESH_PREPASS_CUT][4] = DM_GAME_MESH_PREPASS_CUT;
    __auto_type cut = cut_all[DM_INDEX_MESH_PREPASS_CUT];
#else
    static const uint64_t cut[][4] = DM_GAME_MESH_PREPASS_CUT;
#endif

    for (int i = 0; i < DM_GAME_NMESH_PREPASS_CUT; i++) if (cut[i][0] == prepass && cut[i][1] == colour) return 1;
    return 0;
}
// A depth-only mesh draw is remembered; an EQUAL mesh draw from the indirect record of one in this frame or the one before, into the same depth image, whose pair no row
// lists, gets a [RED] line once per pair: a depth prepass the workaround does not cover (direct draws are not matched: no record ties them)
static void prepass_unlisted(const vka_dstate *d, const p_set_rt *rt, int has_rt, uint64_t key, uint64_t ind, const vka_shader *fs, uint64_t f) {
    uint64_t dep = depth_id(rt, has_rt);
    if (!ind || !dep) return;
    if (depth_only(d, rt, has_rt)) {
        int s = g_dom_next;
        for (int k = 0; k < 16; k++) if (g_dom[k].key == key && g_dom[k].ind == ind) { s = k; break; }
        if (s == g_dom_next) g_dom_next = (g_dom_next + 1) % 16;
        g_dom[s].key = key; g_dom[s].ind = ind; g_dom[s].dep = dep; g_dom[s].frame = f; g_dom[s].fs = fs ? fs->key : 0;
        return;
    }
    if (d->ds.df != NVN_DEPTH_FUNC_EQUAL) return;
    for (int k = 0; k < 16; k++) {
        if (g_dom[k].ind != ind || g_dom[k].dep != dep || f - g_dom[k].frame > 1 || g_dom[k].key == key || prepass_listed(g_dom[k].key, key)) continue;
        int seen = 0;
        for (int j = 0; j < g_unlisted_n; j++) if (g_unlisted[j][0] == g_dom[k].key && g_unlisted[j][1] == key) seen = 1;
        if (seen || g_unlisted_n >= 64) continue;
        g_unlisted[g_unlisted_n][0] = g_dom[k].key; g_unlisted[g_unlisted_n++][1] = key;
        VRED("mesh_prepass_cut: a depth-only draw of mesh %016llx (pixel shader %016llx), then an EQUAL draw of mesh %016llx (pixel shader %016llx) from the same indirect record "
             "and depth image, and no profile row lists the pair: its prepass is drawn as the game asks (dm/gfx/tools/mesh_prepass_pairs.py; rendering.md \"Depth-only mesh "
             "prepass drawn as spikes on Qualcomm's driver\")", (unsigned long long)g_dom[k].key, (unsigned long long)g_dom[k].fs, (unsigned long long)key, fs ? (unsigned long long)fs->key : 0ull);
    }
}
// -1: a prepass draw, not drawn; 1: a colour draw to test LEQUAL for EQUAL; 2 + i: a colour draw that prepass_draw gives its depth first (pair i); 0: neither
static int mesh_cut(const vka_dstate *d, const p_set_rt *rt, int has_rt, uint64_t key, uint64_t ind, vka_shader *fs) {
#ifdef DM_GAME_CATALOG
    static const uint64_t cut_all[][DM_WIDTH_MESH_PREPASS_CUT][4] = DM_GAME_MESH_PREPASS_CUT;
    __auto_type cut = cut_all[DM_INDEX_MESH_PREPASS_CUT];
#else
    static const uint64_t cut[][4] = DM_GAME_MESH_PREPASS_CUT;
#endif

    if (g_fs_sub || g_pp_side) return 0;
    int m = VKA_ENV("DM_VK_MESH_PREPASS_SKIP", -1);
    if (m < 0 ? V.memu || V.driver_id != VK_DRIVER_ID_QUALCOMM_PROPRIETARY : !m) return 0;   // (through compute the driver's mesh stage, whose fault this is, is not used)
    uint64_t vka_frame(void), f = vka_frame() + 1, dep = depth_id(rt, has_rt);
    prepass_unlisted(d, rt, has_rt, key, ind, fs, f);
    for (int i = 0; i < DM_GAME_NMESH_PREPASS_CUT && i < 64; i++) {
        if (key == cut[i][1]) {
            if (d->ds.df != NVN_DEPTH_FUNC_EQUAL) return 0;
            if (!vkpp_colour(&g_pp_dep[i], dep, f)) return 0;   // no prepass draw of the pair cut lately: it was drawn as asked (or not at all), EQUAL as asked
            return cut[i][3] && VKA_ENV("DM_VK_MESH_PREPASS_DEPTH", 1) && prepass_find(i, ind) ? 2 + i : 1;
        }
        if (key != cut[i][0]) continue;
        if (!depth_only(d, rt, has_rt)) return 0;
        // only into a depth image of the shape the pair's colour draws tested EQUAL against in the last 4 frames: a depth-only draw into another (a shadow map) is drawn as asked
        if (!vkpp_prepass(&g_pp_dep[i], dep, f)) return 0;
        if (cut[i][3] && fs) prepass_note(d, i, ind, fs);
        return -1;
    }
    return 0;
}
// The prepass's depth for the colour draw of pair i (mesh_cut): the same draw record with the colour draw's mesh stages and targets, the prepass's pixel shader (moved
// inputs), pixel bindings and depth / stencil / rasterizer state, no colour channel written. 0 = not drawn (the pixel shader refused the move, or the draw stopped
// before its draw command): the caller tests LEQUAL
static int prepass_draw(const vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, int i) {
#ifdef DM_GAME_CATALOG
    static const uint64_t cut_all[][DM_WIDTH_MESH_PREPASS_CUT][4] = DM_GAME_MESH_PREPASS_CUT;
    __auto_type cut = cut_all[DM_INDEX_MESH_PREPASS_CUT];
#else
    static const uint64_t cut[][4] = DM_GAME_MESH_PREPASS_CUT;
#endif

    const prepass_snap *s = prepass_find(i, dw->ind);
    // The borrowed pixel stage and the current mesh stage share the draw's set of descriptor pools.
    if (!s || s->tex_base != d->b.tex_base || s->samp_base != d->b.samp_base) return 0;
    vka_shader *fs = vka_shader_remap(s->fs, cut[i][2]);
    if (!fs) return 0;
    static vka_dstate d2; d2 = *d;
    memcpy(d2.b.ubo[1], s->ubo, sizeof s->ubo); memcpy(d2.b.ssbo[1], s->ssbo, sizeof s->ssbo); memcpy(d2.b.tex[1], s->tex, sizeof s->tex);
    memcpy(d2.b.samp[1], s->samp, sizeof s->samp); memcpy(d2.b.img[1], s->img, sizeof s->img); d2.s_ssbo[1] = s->s_ssbo; d2.s_tex[1] = s->s_tex;
    d2.ds = s->ds; memcpy(d2.st_vmask, s->st_vmask, sizeof d2.st_vmask); memcpy(d2.st_wmask, s->st_wmask, sizeof d2.st_wmask); memcpy(d2.st_ref, s->st_ref, sizeof d2.st_ref);
    d2.poly = s->poly; d2.po = s->po; d2.depth_clamp = s->depth_clamp; d2.dbnd = s->dbnd; d2.color = s->color; d2.alpha_ref = s->alpha_ref; d2.ms = s->ms;
    d2.chmask.mask = 0;
    static _Atomic int logged; if (atomic_fetch_add(&logged, 1) < 4)
        VLOG("mesh_prepass_cut: the depth of prepass %016llx drawn with colour mesh %016llx and pixel shader %016llx (inputs moved), then the colour pass as asked",
             (unsigned long long)cut[i][0], (unsigned long long)cut[i][1], (unsigned long long)s->fs->key);
    g_fs_sub = fs; g_sub_drawn = 0; draw_body(&d2, rt, has_rt, sc, has_sc, dw, NULL); g_fs_sub = NULL;
    return g_sub_drawn;
}
// A task or mesh shader of the draw writes guest memory (vka_prepass.h)
static int mesh_writes(vka_shader *const *sh) {
    for (int st = 6; st <= 7; st++) if (sh[st] && vkpp_binds_write(sh[st]->b, sh[st]->e->bind_count)) return 1;
    return 0;
}
// A cut prepass draw (mesh_cut -1) whose task or mesh shader writes guest memory is still run, with rasterizer discard: its writes happen, nothing is rasterized. Ocarina of
// Time's foliage prepass mesh shaders that write (65a079a285d693a0 and others: an atomic add into a storage buffer per drawn instance) feed what the game draws next; with the
// prepass not run at all, the colour pass of those plants drew nothing (the trees' leaves, flowers and ferns of Kokiri Forest were missing on Qualcomm's driver, 2026-11-12).
// DM_VK_MESH_PREPASS_SIDE=0 (live): not run, as before
static void prepass_side(const vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, vka_shader *const *sh) {
    if (!VKA_ENV("DM_VK_MESH_PREPASS_SIDE", 1) || !mesh_writes(sh)) return;
    static vka_dstate d2; d2 = *d; d2.rast_discard = 1;
    static _Atomic int logged; if (atomic_fetch_add(&logged, 1) < 4)
        VLOG("mesh_prepass_cut: prepass %016llx writes guest memory: run with rasterizer discard, so its writes happen and nothing is rasterized", (unsigned long long)sh[7]->key);
    g_pp_side = 1; draw_body(&d2, rt, has_rt, sc, has_sc, dw, NULL); g_pp_side = 0;
}
// Indirect-count multi-draws (nvnCommandBufferMultiDraw*IndirectCount, hle_nvn.c: one record per draw, each naming the whole multi-draw). NVN's GPU reads the count when
// it runs the draws, so it sees what the work before them wrote. The replay used to read the count on the CPU while recording, which is only right when the count's
// producer finished before the replay reached the draws. With GPU waits honoured (vka_qsched.h) it does not: a queue parked at its wait goes on as soon as the producer on
// the other queue is replayed, before the GPU has run it, so the CPU read last time's count while the GPU drew this time's records. Records past this time's count hold
// whatever the memory held (Mario Kart World 1.8.0 on Turnip: the device was lost in its first race 15-22 s in, with waits on only). Now the multi-draw is made at its
// first record with vkCmdDraw*IndirectCount (drawIndirectCount, Vulkan 1.2) and the later records are passed over (vka_exec.c). Where the device lacks it, the records or
// the count lie outside one buffer range, or DM_VK_MDI_GPU=0 (live): the count read on the CPU at replay, as before
int vka_mdi_gpu(int indexed, uint32_t n, uint32_t stride) {
    if (!V.draw_count || !VKA_ENV("DM_VK_MDI_GPU", 1)) return 0;
    if (!n || stride < (indexed ? 20u : 16u) || (stride & 3) || n > V.props.limits.maxDrawIndirectCount) return 0;
    return indexed ? vk.vkCmdDrawIndexedIndirectCount != NULL : vk.vkCmdDrawIndirectCount != NULL;
}
// The multi-draw's records and its count, each in one buffer range: the GPU reads the count and at most n records from them
static int mdi_ranges(uint64_t ind, uint64_t cnt, uint32_t n, uint32_t st, uint32_t rec, VkBuffer *b, VkDeviceSize *o, VkBuffer *cb, VkDeviceSize *co) {
    return vka_gpu_addr(ind, (uint64_t)(n - 1) * st + rec, b, o) && !(*o & 3) && vka_gpu_addr(cnt, 4, cb, co) && !(*co & 3);
}
// They are not: the count as the CPU reads it now (as before), a draw per record below it
static void mdi_cpu(int indexed, uint64_t ind, uint64_t cnt, uint32_t n, uint32_t st) {
    uint32_t c = 0; if (!cpu_read(cnt, &c, 4)) return;
    VRED_ONCE("indirect-count multi-draw whose records or count are not one buffer range each: its count read on the CPU at replay");
    for (uint32_t i = 0; i < c && i < n; i++) {
        VkBuffer b; VkDeviceSize o; if (!vka_gpu_addr(ind + (uint64_t)i * st, indexed ? 20 : 16, &b, &o) || (o & 3)) continue;
        if (indexed) vk.vkCmdDrawIndexedIndirect(g_cb, b, o, 1, 20); else vk.vkCmdDrawIndirect(g_cb, b, o, 1, 16);
    }
}
// Runs of rasterizer-discard draws (vertex shaders that write memory later draws read) in render passes of their own, and a transfer read of what a run wrote where it ends,
// after nx2android's Vulkan backend (Xenoblade Chronicles 3's slivers and grass there). NVN's GPU runs a pass's draws in order; Adreno runs the vertex shaders of a pass's draws
// in its binning pass, so a draw can read vertices an earlier rasterizer-discard draw of the same pass has not written yet; with barriers alone later passes still met
// unwritten data there, and a 4-byte copy of each written buffer at the run's end settled it. Experimental, default off until a game here is shown to need it:
// DM_VK_RD_SPLIT=1 (live) gives runs a pass of their own; DM_VK_RD_TOUCH=1 (live) adds the read
static int g_rd_prev; static uint64_t g_rd_wa[16]; static int g_rd_nwa; static uint64_t g_rd_runs, g_rd_reads;
static void rd_touch(void) {
    VkBuffer seen[16]; int ns = 0;
    for (int i = 0; i < g_rd_nwa; i++) {
        VkBuffer b; VkDeviceSize o; if (!vka_addr(g_rd_wa[i], 4, &b, &o, NULL)) continue;
        int dup = 0; for (int j = 0; j < ns; j++) dup |= seen[j] == b;
        if (dup) continue;
        seen[ns++] = b;
        vka_span s; if (!vka_scratch(4, 4, &s)) return;
        VkBufferCopy r = {o, s.off, 4}; vka_barrier(g_cb); vk.vkCmdCopyBuffer(g_cb, b, s.buf, 1, &r); vka_barrier(g_cb); g_rd_reads++;
    }
}
static void rd_run(const vka_dstate *d) {
    int rd = d->rast_discard;
    if (rd != g_rd_prev && VKA_ENV("DM_VK_RD_SPLIT", 0)) {
        inst_close(); vka_rp_end();
        if (rd && (++g_rd_runs == 1 || g_rd_runs % 4096 == 0)) VLOG("rasterizer-discard runs in passes of their own: %llu runs, %llu buffer reads at their ends", (unsigned long long)g_rd_runs, (unsigned long long)g_rd_reads);
    }
    if (rd) {
        if (!g_rd_prev) g_rd_nwa = 0;
        for (int r = 0; r < 16 && g_rd_nwa < 16; r++) { uint64_t x = d->b.ssbo[0][r].addr; int have = 0; for (int i = 0; i < g_rd_nwa; i++) have |= g_rd_wa[i] == x; if (x && !have) g_rd_wa[g_rd_nwa++] = x; }
    } else if (g_rd_prev && !R.on && VKA_ENV("DM_VK_RD_TOUCH", 0)) rd_touch();
    g_rd_prev = rd;
}
static void draw_body(vka_dstate *d, const p_set_rt *rt, int has_rt, const p_scissor *sc, int has_sc, const p_draw *dw, const p_draw_idx *di) {
    if ((!dw && !di) || !g_cb || !draws_on() || !statics()) { g_skipped++; return; }
    if (RUN.open && RUN.fast && di && !dw && g_inst_on && inst_fast(d, rt, has_rt, sc, has_sc, di)) {   // DM_VK_INSTANCE: the run's next object, no walk
        if (VKA_ENV("DM_VK_SHADER_STATS", 0) && g_ss_last >= 0) { ss_ent *e = &g_ss[g_ss_last]; e->draws++; e->joined++; e->inst++; e->verts += di->count > 0 ? di->count : 0; ss_tick(); }
        return;
    }
    if (!d->inited) vka_dstate_reset(d);
    uint64_t mdi = dw ? dw->mdi_cnt : di->mdi_cnt; int mdi_i = dw ? dw->mdi_i : di->mdi_i; uint32_t mdi_n = 0, mdi_st = 0;
    if (mdi && vka_mdi_gpu(di != NULL, dw ? dw->mdi_n : di->mdi_n, dw ? dw->mdi_stride : di->mdi_stride)) {   // made whole at its first record, the count read by the GPU
        if (mdi_i) return;   // (vka_exec.c passes the later records over)
        mdi_n = dw ? dw->mdi_n : di->mdi_n; mdi_st = dw ? dw->mdi_stride : di->mdi_stride;
        static _Atomic int logged; if (!atomic_exchange(&logged, 1)) VLOG("indirect-count multi-draws: each made whole at its first record, its count read by the GPU (vkCmdDraw*IndirectCount; DM_VK_MDI_GPU=0: read on the CPU at replay)");
    } else if (mdi) { uint32_t cnt = 0; if (!cpu_read(mdi, &cnt, 4) || (uint32_t)mdi_i >= cnt) { vka_rtlog_skip(rt, has_rt, d, "not drawn: past its multi-draw's count as the CPU reads it"); return; }   // past the multi-draw's count (read now: a count the GPU writes in this submission is not seen)
               VRED_ONCE("indirect-count multi-draws read their count on the CPU at replay (no drawIndirectCount, a stride it does not take, or DM_VK_MDI_GPU=0)"); }
    d->b.base_instance = (uint32_t)(dw ? dw->base_instance : di->base_instance);
    vka_shader *sh[VKA_NSTAGE] = {0}; unsigned bad = 0;
    PT(0);
    // An NVN2 mesh draw (nvnCommandBufferDrawMeshTasks, hle_nvn.c): the task (optional) and mesh shaders of one program, the fragment stage's shader, in a mesh pipeline
    // (vka_pso.c pstate_fill) drawn with vkCmdDrawMeshTasksEXT: no vertex input, primitive type or index buffer
    int mesh = dw && dw->prim == NVN_PRIM_MESH;
    memu_ent *memu_e = NULL;   // a mesh draw through compute (vka_memu_draw.inc): drawn as a vertex draw of the arena
    int eq_relax = 0;   // mesh_cut: EQUAL drawn as LEQUAL
    int tfc = 0;   // this draw captures transform feedback (vka_tf.c)
    if (mesh) {
        if (!V.mesh && !V.memu) SKIPD(VKS_MESH, "mesh draw (nvnCommandBufferDrawMeshTasks) on a device without VK_EXT_mesh_shader (or DM_VK_MESH=0): skipped");
        // The program whose task and mesh shaders run: the fragment stage's when it has a mesh shader (a program's stages are bound together), else the one bound at the
        // mesh stage bit. Task and mesh come from the same program (a program's task shader feeds its own mesh shader)
        const prog_t *mp = vka_bound_program(d, 7);
        { vka_shader *m = NULL; unsigned b2 = 0; if (d->bst[1] && d->bst[1] != d->bst[7] && resolve(vka_bound_program(d, 1), 7, &m, &b2) && (m || (b2 & 1u << 7))) mp = vka_bound_program(d, 1); }
        if (!resolve(mp, 6, &sh[6], &bad) || !resolve(mp, 7, &sh[7], &bad) || !resolve(vka_bound_program(d, 1), 1, &sh[1], &bad)) SKIP("mesh draw skipped: no shader library");
        if (bad) { g_skipped++; SKIP_COUNT(bad); return; }   // a refused or missing shader (logged when it was made; a missing one is not the device's: vka_skipwarn.h)
        if (!sh[7]) SKIP("mesh draw with no mesh shader bound: skipped");
        if (vegetation_cut(d, sh)) return;
        // Diagnostics: DM_VK_MESH_LOG=1 logs each (task, mesh, pixel) shader triple once with its first draw's workgroups; DM_VK_MESH_SKIP=<mesh key>,... skips the mesh
        // draws of those mesh shaders (a wrong mesh draw found by taking draws away in a replay)
        if (VKA_ENV("DM_VK_MESH_LOG", 0)) { static uint64_t seen[256][2]; static int ns; uint64_t a = sh[7]->key, b = sh[1] ? sh[1]->key : 0; int k = 0;
            while (k < ns && !(seen[k][0] == a && seen[k][1] == b)) k++;
            if (k == ns && ns < 256) { seen[ns][0] = a; seen[ns++][1] = b;
                VLOG("mesh draw: task %016llx mesh %016llx pixel %016llx, %s %d workgroups%s", sh[6] ? (unsigned long long)sh[6]->key : 0ull, (unsigned long long)a, (unsigned long long)b,
                     dw->ind ? "indirect" : "direct", dw->count, (sh[7]->e->flags & DMSH_VK_F_MESH_PRIM) ? ", per-primitive outputs" : ""); } }
        { const char *sk = VKA_ENV_STR("DM_VK_MESH_SKIP"); char hex[17]; snprintf(hex, sizeof hex, "%016llx", (unsigned long long)sh[7]->key);
          if (sk && *sk && strstr(sk, hex)) { g_skipped++; return; } }
        { int c = mesh_cut(d, rt, has_rt, sh[7]->key, dw->ind, sh[1]);   // profile mesh_prepass_cut (a workaround)
          if (c < 0) { prepass_side(d, rt, has_rt, sc, has_sc, dw, sh); g_skipped++; return; }
          eq_relax = c == 1 || (c >= 2 && !prepass_draw(d, rt, has_rt, sc, has_sc, dw, c - 2)); }
        if (g_fs_sub) sh[1] = g_fs_sub;   // prepass_draw's depth: the prepass's pixel shader, its inputs moved for this mesh module
        if (d->bst[6] && d->bst[6] != (mp == vka_bound_program(d, 1) ? d->bst[1] : d->bst[7])) VRED_ONCE("mesh draw: a program bound at the task stage bit apart from the mesh program; drawn with the mesh program's own task shader, if any");
        // A pixel shader with per-primitive inputs reads what its mesh shader writes per primitive (Vulkan matches only equally decorated interfaces). The other way round
        // (a mesh shader with per-primitive outputs, a pixel shader without the decoration: vk_android_build.py leaves a pixel shader also drawn with vertex shaders per
        // vertex) the flags cannot tell whether it reads those locations: a red line
        if (sh[1] && (sh[1]->e->flags & DMSH_VK_F_MESH_PRIM) && !(sh[7]->e->flags & DMSH_VK_F_MESH_PRIM))
            SKIP("mesh draw: pixel shader %016llx reads per-primitive inputs that mesh shader %016llx does not write: skipped", (unsigned long long)sh[1]->key, (unsigned long long)sh[7]->key);
        if (sh[1] && !(sh[1]->e->flags & DMSH_VK_F_MESH_PRIM) && (sh[7]->e->flags & DMSH_VK_F_MESH_PRIM))
            VRED_ONCE("mesh draw: mesh shader %016llx writes per-primitive outputs and pixel shader %016llx has no per-primitive inputs: any it reads there are undefined", (unsigned long long)sh[7]->key, (unsigned long long)sh[1]->key);
        if (dw->first && !V.memu) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("mesh draw with first workgroup %d (count %d): drawn from 0 (the translated task / mesh shaders read their workgroup index with no base; open)", dw->first, dw->count); }
        if (!dw->ind && dw->count <= 0) return;
        if (d->tf_on) VRED_ONCE("transform feedback with a mesh draw: drawn without capture");
        if (V.memu) {   // through compute: its mesh work was done before the pass opened; it draws the arena with the mesh shader's vertex shader
            memu_e = memu_find();
            if (!memu_e) { vka_memu_n_skip++; SKIP("mesh draw through compute that the look-ahead did not prepare: skipped"); }
            if (!memu_e->ok) { g_skipped++; g_skip_dev[VKS_SHADER]++; return; }   // (logged where its shaders were refused)
            if (memu_e->ms != sh[7] || memu_e->ts != sh[6]) {   // the look-ahead's state at this draw was not the replay's: its compute work and vertex shader are another program's
                vka_memu_n_skip++;
                SKIP("mesh draw through compute prepared for mesh %016llx, drawn with mesh %016llx (the look-ahead's state differed): skipped", memu_e->ms ? (unsigned long long)memu_e->ms->key : 0ull, (unsigned long long)sh[7]->key);
            }
            sh[0] = memu_e->vs; sh[6] = sh[7] = NULL; mesh = 0;
        }
    } else {
        for (int st = 0; st < 5; st++) if (!resolve(vka_bound_program(d, st), st, &sh[st], &bad)) SKIP("draw skipped: no shader library");
        if (bad) { g_skipped++; SKIP_COUNT(bad); return; }   // a refused or missing shader (logged when it was made; a missing one is not the device's: vka_skipwarn.h)
        if (!sh[0]) SKIP("draw with no vertex shader bound: skipped");
        if (sh[1] && (sh[1]->e->flags & DMSH_VK_F_MESH_PRIM)) SKIP("pixel shader %016llx reads per-primitive mesh outputs and is drawn with a vertex shader: skipped", (unsigned long long)sh[1]->key);
        // Transform feedback is captured where it can be (vka_tf.c): the draw then takes the vertex shader's capture variant. Where it cannot (the reason is logged once
        // there), the draw is made as before: skipped under rasterizer discard, else drawn without capture
        if (d->tf_on && !g_pp_side) { vka_shader *tv = vka_tf_capture(sh, d, dw, di); if (tv) { sh[vka_tf_stage()] = tv; tfc = 1; } }   // (the vertex shader's variant, or the geometry shader's: xfb_gs)
        if (d->rast_discard && d->tf_on && !tfc) SKIP("transform feedback not captured (the reason is logged once, above): the draw is skipped");
        if (d->tf_on && !tfc) VRED_ONCE("transform feedback not captured (the reason is logged once, above): the draw is drawn without capture");
    }
    // DM_VK_DRAW_SKIP_KEY=<pixel shader key>,... (diagnostic): the draws of those pixel shaders are not drawn (their pass still opens and clears), to see a pass's share of the picture
    { static char sk[1024]; static int got; if (!got) { const char *e = VKA_ENV_STR("DM_VK_DRAW_SKIP_KEY"); snprintf(sk, sizeof sk, "%s", e ? e : ""); got = 1; }
      if (sk[0] && sh[1]) { char hex[17]; snprintf(hex, sizeof hex, "%016llx", (unsigned long long)sh[1]->key); if (strstr(sk, hex)) { g_skipped++; return; } } }
    if (d->poly.cull == NVN_FACE_FRONT_AND_BACK && !d->rast_discard) { vka_rtlog_skip(rt, has_rt, d, "not drawn: both faces culled"); return; }
    if (!g_pp_side) rd_run(d);   // rasterizer-discard runs (above draw_body)
    int prim = dw ? dw->prim : di->prim, expand = 0;
    VkPrimitiveTopology topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;   // (a mesh pipeline's: every translated mesh shader outputs triangles)
    if (memu_e) topo = memu_e->points ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    else if (!mesh) {
        topo = topology(prim, &expand);
        if (expand < 0) SKIP("primitive type %d not on Vulkan: the draw is skipped", prim);
        if (topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST) {
            if (!V.tess) SKIP("tessellation requires a Vulkan device with tessellationShader");
            if (!sh[3] || !sh[4]) SKIP("tessellation requires both control and evaluation shaders");
            if (d->patch_size < 1 || d->patch_size > 32 ||
                (uint32_t)d->patch_size > V.props.limits.maxTessellationPatchSize)
                SKIP("tessellation: invalid patch size %d", d->patch_size);
        }
    }
    uint64_t ind = memu_e ? 0 : dw ? dw->ind : di->ind;
    // Indirect counts can be written on the GPU in this submission. Keep the
    // existing strip approximation until the GPU converter handles pairs.
    if (expand == 3 && ind) { expand = 0; topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; }
    // A geometry shader that writes memory makes those writes in the run that claims its primitive (vka_spv_gs_claim): a zeroed word per primitive at VKA_GS_CLAIM_BINDING.
    // Primitive IDs restart with each instance and an indirect draw's count is the GPU's, so those draws take the shader as it is (each run writing)
    g_claim_words = 0;
    if (sh[2] && sh[2]->gs_fx > 0) {
        int inst_n = dw ? dw->instances : di->instances;
        if (!ind && inst_n <= 1) { int32_t c = dw ? dw->count : di->count; g_claim_words = c > 0 ? (uint32_t)c : 1; }
        else VRED_ONCE("geometry shader %016llx writes memory in an %s draw: drawn without the claim, its writes repeated by the device's runs of each primitive", (unsigned long long)sh[2]->key, ind ? "indirect" : "instanced");
    }
    // Quads or a line loop drawn indirectly. A single non-indexed quad draw is converted on the GPU (vka_exec.c qdx: its record read where the GPU draws it).
    // Every other one (indexed quads, a line loop, a multi-draw of quads, or no conversion: DM_VK_QUAD_IND=0) has its indices made on the CPU (below), so its record
    // is read there too, as the game wrote it before the submission (one the GPU writes in this same submission reads stale: a red line once). Fire Emblem: Three
    // Houses' KTGL 2D path draws some frames this way; the draws were skipped
    p_draw dwc; p_draw_idx dic;
    if (expand && ind && !(expand == 1 && dw && !dw->mdi_cnt && vka_qdx_args(ind, NULL, NULL))) {
        if (mdi_n) SKIP("an indirect-count multi-draw of quads or a line loop counted by the GPU: skipped");
        uint32_t r[5] = {0};
        if (!cpu_read(ind, r, di ? 20 : 16)) SKIP("indirect draw of quads or a line loop: its record at %#llx is not readable: skipped", (unsigned long long)ind);
        VRED_ONCE("indirect draws of quads or a line loop read their record on the CPU at replay (first: %u vertices, %u instances)", r[0], r[1]);
        if (dw) { dwc = *dw; dwc.count = (int32_t)r[0]; dwc.instances = (int32_t)r[1]; dwc.first = (int32_t)r[2]; dwc.base_instance = (int32_t)r[3]; dwc.ind = 0; dw = &dwc; }
        else { dic = *di; dic.count = (int32_t)r[0]; dic.instances = (int32_t)r[1]; dic.ibuf += (uint64_t)r[2] * (di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4); dic.base_vertex = (int32_t)r[3]; dic.base_instance = (int32_t)r[4]; dic.ind = 0; di = &dic; }
        d->b.base_instance = (uint32_t)(dw ? dw->base_instance : di->base_instance);
        ind = 0;
    }
    if (!mesh && sh[1] && skip_fs(sh[1]->key)) { g_skipped++; return; }
    if (bisect_drop(sh) || vka_cap_dry()) { g_skipped++; return; }   // (a dry capture: nothing more goes to the GPU, vka_capture.c)
    if (!mesh && VKA_ENV("DM_VK_SHADER_STATS", 0)) {
        int slot = ss_slot(sh[0]->key, sh[1] ? sh[1]->key : 1, sh[2] ? sh[2]->key : 0); g_ss_last = slot;
        if (slot >= 0) { ss_ent *e = &g_ss[slot]; int32_t c = dw ? dw->count : di->count; int inst = dw ? dw->instances : di->instances; if (inst < 1) inst = 1;
                         e->draws++; e->inst += inst; if (ind) e->ind++; else e->verts += (double)(c > 0 ? c : 0) * inst; }
        ss_tick();
    }

    PT(1);
    // The last draw's shaders' layout (layouts live as long as the device): the layout table's lock and hash a draw
    static vka_shader *lsh[VKA_NSTAGE]; static vka_layout llay; static int lok;
    vka_layout lay;
    if (lok && !memcmp(lsh, sh, sizeof lsh)) lay = llay;
    else { lok = 0; if (!vka_layout_of(sh, 0, &lay)) SKIP("draw skipped: no pipeline layout"); memcpy(lsh, sh, sizeof lsh); llay = lay; lok = 1; }
    // Images first used by this draw are made (cleared or uploaded) outside the render pass, then the pass opens over the bound targets
    PT(2);
    walk_all(d, sh);
    {   // DM_VK_BIND_LOG: a draw whose vertex or pixel shader is one of those keys logs its stages' bindings too, as a dispatch does (the first 12 draws in all)
        static _Atomic int nb; int hit = bind_log_hit(sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0);
        trace_bindings(sh, 0, hit);
        if (hit > 0 && atomic_fetch_add(&nb, 1) < 12)
            for (int st = 0; st < VKA_NSTAGE; st++) if (sh[st]) for (int i = 0; i < g_wk.n[st]; i++) { const vka_res *x = &g_wk.r[st][i]; char why[320] = "";
                if ((x->what == VKA_R_TEX || x->what == VKA_R_IMG) && x->tid) vka_tex_id_desc(x->tid, why, sizeof why);
                VLOG("bindings of draw %016llx stage %d: binding %u elem %u what %u desc %u dim %#x flags %#x tid %d sid %d addr %#llx size %#llx %s", (unsigned long long)sh[st]->key, st,
                     x->binding, x->elem, x->what, x->desc, x->dim, x->flags, x->tid, x->sid, (unsigned long long)x->addr, (unsigned long long)x->size, why); }
    }
    if (make_images(d, sh, 1)) { vka_rp_end(); make_images(d, sh, 0); }
    if (R.on && R.omitted && (R.omitted & draw_rast_colors(sh[1], d))) vka_rp_end();
    int same = R.on && rt_same(rt, has_rt, &R.rt);
    if (R.on && g_pass_keep && !same) vka_rp_end();   // a SET_RT of other targets ends the pass here, before the checks below (its end is no late barrier)
    if (R.on && R.bar_pending && bar_hazard(sh, d)) { g_bar_late++; vka_rp_end(); }   // the game barrier taken inside the pass is needed here: the pass ends (its full barrier) first
    if (R.on && UB.n && ub_hazard(d, sh, mesh, dw, di)) vka_rp_end();
    if (R.on && (R.df || R.sf) && same) { unsigned ds; if (ds_feedback(sh, d, &ds)) vka_rp_end(); else R.dread |= (int)ds; }
    uint64_t tstats = 0;   // DM_VK_TEX_STATS: this draw's fragment shader, its inputs' level 0 scanned and logged
    if (sh[1] && !d->rast_discard && ((vka_nan_on() >= 2 && vka_nan_probe(sh[1]->key)) || (vka_texstats_probe(sh[1]->key) && (tstats = sh[1]->key)))) {   // DM_VK_NANSCAN_FS: this draw's sampled textures, scanned before it
        vka_rp_end();   // (before the lookups: vka_tex_id_img and texstats_table may record a first upload or clear)
        char why[8]; int n = vka_walk(&d->b, 1, sh[1]->e, sh[1]->b, sh[1]->lib->h->ssbo_align, 0, rd_cb, NULL, g_res, 512, NULL, why, sizeof why), m = 0;
        static vka_img *ims[64]; static int bs[64], ts[64];
        for (int i = 0; i < n && m < 64; i++) if (g_res[i].what == VKA_R_TEX && g_res[i].tid) { ims[m] = vka_tex_id_img(g_res[i].tid, g_cb); bs[m] = g_res[i].binding; ts[m++] = g_res[i].tid;
            static _Atomic int nd; if (tstats ? vka_texstats_desc_new(tstats, (int)g_res[i].binding, g_res[i].tid) : atomic_fetch_add(&nd, 1) < 32) { char why[320]; vka_tex_id_desc(g_res[i].tid, why, sizeof why); vka_img *im = ims[m - 1];
                if (VKA_ENV_STR("DM_VK_NANSCAN_DUMP") && im && im->d.format >= 0x79 && im->d.format <= 0x94) vka_tex_id_dump(g_res[i].tid);
                vka_tex_id_check(g_res[i].tid);
                VLOG("%s: fragment %016llx input binding %u dim %#x texture ID %d sampler %d: %s; image inited %d gpu_owned %d track %d", tstats ? "tex stats" : "NaN scan", (unsigned long long)sh[1]->key, g_res[i].binding, g_res[i].dim, g_res[i].tid, g_res[i].sid, why, im ? im->inited : -1, im ? im->gpu_owned : -1, im ? im->track : -1); } }
        if (tstats) m = texstats_table(&d->b, sh[1]->key, g_res, n, ims, bs, ts, m, 64);   // DM_VK_TEX_STATS_TABLE: the record table's bindless textures too
        vka_nan_inputs(g_cb, ims, bs, ts, m, tstats);
    }
    int vp_unbound = mesh || sh[2] || sh[4] || d->poly.mode != NVN_POLYGON_MODE_FILL || topo_class(topo) != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST || vka_vertex_hook != NULL;   // (the scissor still bounds it)
    // Switch back to the guest attachments before any later colour draw.
    if (R.on && R.df != VK_FORMAT_UNDEFINED && R.layers == 1 && R.samples == 1) {
        int need = sh[1] && sh[1]->depth_color && d->ds.dt && d->ds.dw && !d->rast_discard;
        if (need != R.depth_color) vka_rp_end();
        else if (V.qcom_old && !R.ncolor && !R.mask_color && has_rt && !rt->n && mask_color_draw(sh[1], d)) vka_rp_end();   // the rest of the pass with the target
    }
    int fresh = !R.on;
    if (!rp_begin(rt, has_rt, sc, has_sc, d, vp_unbound, sh[1])) { g_skipped++; return; }
    if (fresh && R.rt_cont && (R.df || R.sf)) {   // it opened with clears a SET_RT of these targets came after: a draw sampling a cleared plane reads them stored, from a pass begun again
        unsigned ds; if (ds_feedback(sh, d, &ds)) { vka_rp_end(); if (!rp_begin(rt, has_rt, sc, has_sc, d, vp_unbound, sh[1])) { g_skipped++; return; } }
    }
    if ((R.df || R.sf) && R.dread != VKDS_BOTH) R.dread |= (int)depth_sampled(sh, d);
    if (!R.zwrote && !d->rast_discard && R.df && d->ds.dt && d->ds.dw) R.zwrote = 1;
    if (!R.swrote && !d->rast_discard && R.sf && stencil_writes(d)) R.swrote = 1;
    if (!R.swrite && draw_writes(sh, d)) R.swrite = 1;   // (a game barrier in this pass from now on ends it: vka_rp_game_barrier)
    d->b.samples = R.samples;
    vka_gkey k; memset(&k, 0, V.vin_dyn ? offsetof(vka_gkey, va) : sizeof k);   // (va, vb: only without vertex input dynamic state, vin_build; the pipeline lookup reads no further then)
    k.ncolor = (uint8_t)R.ncolor; k.samples = (uint8_t)R.samples; k.dfmt = R.df; k.sfmt = R.sf;
    tex_masks(sh, k.tex_u, k.tex_s);
    if (g_fs_sub) { int rg = vka_shader_tex_range(g_fs_sub);   // a texture retype starts from the library's module, not the moved inputs: not drawn (the colour draw then tests LEQUAL)
                    if (rg >= 0 && rg < 5 && (k.tex_u[rg] | k.tex_s[rg])) { VRED_ONCE("mesh_prepass_cut: the prepass's pixel shader %016llx reads integer textures: its depth not drawn", (unsigned long long)g_fs_sub->key); return; } }
    k.topo = mesh ? 0 : (uint8_t)topo_class(topo);
    k.patch_cp = k.topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST ? (uint8_t)d->patch_size : 0;
    if (k.patch_cp && d->bst[4]) {
        k.tess_mode = (uint8_t)vka_tess_mode(vka_program_tess_decl(vka_bound_program(d, 4), 4),
                                           vka_program_tess_decl(vka_bound_program(d, 3), 3));
    }
    k.poly_mode = (uint8_t)(d->poly.mode == NVN_POLYGON_MODE_LINE && V.fill_lines ? VK_POLYGON_MODE_LINE : d->poly.mode == NVN_POLYGON_MODE_POINT && V.fill_lines ? VK_POLYGON_MODE_POINT : VK_POLYGON_MODE_FILL);
    k.depth_clamp = d->depth_clamp && V.depth_clamp; k.a2c = d->ms.a2c != 0;
    if (d->color.logic_op != NVN_LOGIC_OP_COPY && V.logic_op) { k.logic_en = 1; k.logic_op = (uint8_t)d->color.logic_op; }
    k.gl_depth = !vka_depth_zero();
    const vka_shader *fs = d->rast_discard ? NULL : sh[1];
    // A blendable colour 0 can take the library's dual-source module or one made from the base. Integer attachments use the pipeline's retype below.
    int variant = DMSH_VK_MOD_BASE;
    if (fs && !g_fs_sub) {   // (prepass_draw's pixel shader has only its base module, moved inputs; it writes no colour)
        if (R.ncolor && R.cf[0] && R.ckind[0] == 0 && (d->color.blend_en & 1) && V.dual_src) {
            blend_st b0 = adv_blend(d->blend[0]);
            if ((is_src1(b0.src_rgb) || is_src1(b0.dst_rgb) || is_src1(b0.src_a) || is_src1(b0.dst_a)) && vka_shader_has_dual((vka_shader *)fs)) variant = DMSH_VK_MOD_DUAL;
        }
    }
    if (fs && (fs->e->flags & DMSH_VK_F_ALPHA_TEST) && d->color.alpha_func != NVN_ALPHA_FUNC_ALWAYS) k.alpha_func = (uint8_t)d->color.alpha_func;
    // A float output into an integer attachment: the base module with exactly the outputs at the pipeline's UINT / SINT attachments retyped as the integer vectors of their
    // bits (VKA_FS_RETYPE, vka_spv_fout_retype), which is what the hardware writes. DM_VK_FOUT_RETYPE=0: not written (test only)
    // Only a module that was rewritten is used (one the rewrite refuses falls back to the base module, whose float outputs those targets then do not take: written = 0 below).
    // MOD_DUAL is selected only for a float target 0, and its second output belongs to that target's blend.
    if (fs && !g_fs_sub && variant == DMSH_VK_MOD_BASE && VKA_ENV("DM_VK_FOUT_RETYPE", 1)) {
        uint32_t fu = 0, fsm = 0;
        for (uint32_t i = 0; i < R.ncolor; i++) if (R.cf[i] && (R.ckind[i] == 1 || R.ckind[i] == 2) && (fs->e->fout_mask >> i & 1) && (fs->e->fout_types >> (2 * i) & 3) == DMSH_VK_TYPE_FLOAT) { if (R.ckind[i] == 1) fu |= 1u << i; else fsm |= 1u << i; }
        if ((fu | fsm) && vka_shader_fout_retyped((vka_shader *)fs, fu, fsm)) variant = VKA_FS_RETYPE;
    }
    // Material resolves select a subset of the screen by stored depth.
    // Early tests cannot commit depth or stencil before a discard. They can
    // change samples-passed counts, so the counted case requires opt-in.
    // DM_VK_EARLY_BOUNDS=0 disables this variant, 1 excludes active queries,
    // 2 also allows counted draws. The module checks its own side effects.
    if (fs && !g_fs_sub && V.depth_bounds && k.dfmt && d->dbnd.on && !d->ds.dw && !d->ds.st &&
        !k.a2c && !k.alpha_func && k.samples == 1 && !(fs->e->flags & DMSH_VK_F_SUBGROUP)) {
        float bounds[2];
        int mode = VKA_ENV("DM_VK_EARLY_BOUNDS", 1);
        k.early_bounds = (mode == 2 || (mode == 1 && !vka_oq_counting())) &&
                         dbnd_resolve(1, d->dbnd.lo, d->dbnd.hi, bounds) == DBND_TEST;
    }
    k.fs_variant = (uint8_t)variant; k.gs_fx = g_claim_words != 0;
    int src1_used = 0;
    for (uint32_t i = 0; i < R.ncolor; i++) {
        k.cfmt[i] = R.cf[i];
        if (R.depth_color) {
            if (fs && fs->depth_color) k.att[i].mask = VK_COLOR_COMPONENT_R_BIT;
            continue;
        }
        if (!R.cf[i] || R.mask_color) continue;
        uint32_t m = d->chmask.mask >> (4 * i) & 0xf;
        // In a dual-source module output 1 feeds target 0's blend, so target 1 keeps its contents.
        int written = fs && (fs->e->fout_mask >> i & 1) && !(variant == DMSH_VK_MOD_DUAL && i == 1);
        int out_cls = !fs ? 0 : (int)(fs->e->fout_types >> (2 * i) & 3);
        int att_cls = R.ckind[i] == 1 ? DMSH_VK_TYPE_UINT : R.ckind[i] == 2 ? DMSH_VK_TYPE_SINT : DMSH_VK_TYPE_FLOAT;
        if (variant == VKA_FS_RETYPE && out_cls == DMSH_VK_TYPE_FLOAT && att_cls != DMSH_VK_TYPE_FLOAT) out_cls = att_cls;   // (retyped in the module: vka_pso.c fout_masks)
        if (written && out_cls != att_cls) {   // Vulkan leaves a class mismatch undefined: leave the target unwritten if its output still has the wrong class
            static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("fragment shader %016llx writes a %s output to a %s target %u: that target is not written", (unsigned long long)fs->key,
                                                                       out_cls == 0 ? "float" : out_cls == 1 ? "sint" : "uint", att_cls == 0 ? "float" : att_cls == 1 ? "sint" : "uint", i);
            written = 0;
        }
        k.att[i].mask = written ? (uint8_t)(m & fs->fcomp[i]) : 0;   // outputs, and components of an output, the shader does not write leave the target as it was (Maxwell writes only the shader's outputs)
        if (written && (d->color.blend_en >> i & 1) && att_cls == DMSH_VK_TYPE_FLOAT) {
            blend_st b = adv_blend(d->blend[i]);
            if (variant != DMSH_VK_MOD_DUAL && (is_src1(b.src_rgb) || is_src1(b.dst_rgb) || is_src1(b.src_a) || is_src1(b.dst_a))) {   // no second source: it reads as zero
                src1_used = 1; b.src_rgb = zero_src1(b.src_rgb); b.dst_rgb = zero_src1(b.dst_rgb); b.src_a = zero_src1(b.src_a); b.dst_a = zero_src1(b.dst_a); }
            k.att[i] = (typeof(k.att[i])){1, (uint8_t)bfac(b.src_rgb), (uint8_t)bfac(b.dst_rgb), (uint8_t)bop(b.eq_rgb), (uint8_t)bfac(b.src_a), (uint8_t)bfac(b.dst_a), (uint8_t)bop(b.eq_a), (uint8_t)m};
        }
    }
    if (src1_used) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4)
        VRED("pixel shader %016llx: a SRC1 blend factor with no dual-source module (%s): the second source reads as zero", (unsigned long long)(fs ? fs->key : 0),
             !V.dual_src ? "the device has no dualSrcBlend" : variant != DMSH_VK_MOD_BASE ? "an integer-output variant"
             : "only target 0 takes a second source, from a pixel shader whose colour outputs are exactly the float outputs 0 and 1"); }

    PT(3);
    if (!mesh) vin_build_kept(d, sh[0], &k);
    PT(4);
    uint32_t nc_w = 0; int opq_w = 0;
    for (uint32_t i = 0; i < R.ncolor; i++) if (k.cfmt[i] && k.att[i].mask) { nc_w++; if (!k.att[i].en) opq_w = 1; }
    int ds_w = !d->rast_discard && (((R.df != VK_FORMAT_UNDEFINED) && d->ds.dt && d->ds.dw) || ((R.sf != VK_FORMAT_UNDEFINED) && d->ds.st && (d->st_wmask[0] || d->st_wmask[1])));
    int ztest = R.df != VK_FORMAT_UNDEFINED && d->ds.dt && d->ds.df >= NVN_DEPTH_FUNC_NEVER && d->ds.df < NVN_DEPTH_FUNC_ALWAYS;   // (a test that always passes limits nothing)
    int wait_why = vkpg_draw_waits(draw_writes(sh, d), d->rast_discard != 0 || d->tf_on != 0, ds_w, opq_w, ztest, ztest && d->ds.df == NVN_DEPTH_FUNC_EQUAL, nc_w, R.full_w, R.full_h);
    // Older Qualcomm drivers intermittently lose alpha-tested coverage when all
    // colour writes are masked in a depth prepass. Keep one colour output alive
    // without changing the target: alpha on RGB11F, which stores none, or a
    // component the shader writes on RGBA8, blended as zero of it plus the target.
    // A pass without colour targets has one of its own for them (rp_begin).
    if (R.mask_color) k.att[0].mask = mask_color_draw(fs, d) ? VK_COLOR_COMPONENT_R_BIT : 0;
    else if (V.qcom_old && !nc_w && ds_w && d->ds.dt && d->ds.dw && k.ncolor && fs &&
        (fs->e->fout_mask & 1) && (fs->e->fout_types & 3) == DMSH_VK_TYPE_FLOAT) {
        if (k.cfmt[0] == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && (fs->fcomp[0] & VK_COLOR_COMPONENT_A_BIT))
            k.att[0].mask = VK_COLOR_COMPONENT_A_BIT;
        else if (k.cfmt[0] == VK_FORMAT_R8G8B8A8_UNORM && fs->discards && (fs->fcomp[0] & 15))
            k.att[0] = (typeof(k.att[0])){1, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD,
                                          (uint8_t)(fs->fcomp[0] & -fs->fcomp[0])};
    }
    uint64_t pipe_begin = g_cost ? cntvct() : 0;
    VkPipeline p = vka_gfx_pipeline_wait(sh, &lay, &k, wait_why);
    if (g_cost) g_cost->pipeline += cntvct() - pipe_begin;
    if (!p && vka_pso_wait) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 64)
        VLOG("draw skipped while its pipeline is made (vertex %016llx fragment %016llx): %ux%u, %u colour target%s written, %s, depth test %d, frame %llu (the first 64 are logged)",
             (unsigned long long)(sh[0] ? sh[0]->key : 0), (unsigned long long)(fs ? fs->key : 0), R.full_w, R.full_h, nc_w, nc_w == 1 ? "" : "s", opq_w ? "opaque" : "blended", d->ds.dt ? (int)d->ds.df : 0,
             (unsigned long long)vka_exec_frame()); }
    if (!p) { g_skipped++; if (vks_pipeline_counts(vka_pso_wait)) g_skip_dev[VKS_PIPELINE]++; return; }   // the driver refused it (logged when it was made); one still being made in the background is not the driver's (vka_skipwarn.h)
    // DM_VK_INSTANCE: a direct indexed draw of one instance with only vertex and pixel shaders, their base modules and no retyped inputs may join the open run (its
    // instanced pipeline stays bound) or start one (decided at the sets, below)
    VkBuffer i_ib = VK_NULL_HANDLE; VkDeviceSize i_io = 0; VkIndexType i_it = VK_INDEX_TYPE_UINT16;
    int list_restart = !mesh && di && !di->ind && !expand && d->restart.on && topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    int icand = g_inst_on && !list_restart && !mesh && di && !di->ind && !expand && di->instances <= 1 && d->b.base_instance == 0 && sh[1] && !sh[2] && !sh[3] && !sh[4] && !d->rast_discard && !tfc   // (a capture is drawn alone)
                && !(k.vin_u | k.vin_s) && k.fs_variant == DMSH_VK_MOD_BASE && lay.push && vka_enc_on() && inst_ib(di, &i_ib, &i_io, &i_it);
    int ijoin = icand && RUN.open && p == RUN.base.p && DY.valid && DY.pipe == RUN.ipipe && vka_enc_total() == RUN.mark && inst_same_draw(&RUN.base, i_ib, i_io, i_it, di, d);
    if (!ijoin) {
        if (RUN.open) inst_close();
        // Older Qualcomm drivers can lose unchanged vertex uniforms across
        // a graphics pipeline change even when both layouts are identical.
        // Re-send set 0 once, keeping partial pushes on subsequent draws.
        if (V.qcom_old && (!DY.valid || DY.pipe != p)) g_pd[0].n = 0;
        if (!DY.valid || !g_dyn_filter || DY.pipe != p) {
            vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); DY.pipe = p;
            if (g_pipe_forget_ds || mesh || DY.last_mesh) VB.vin_stale = 1;
            if (g_pipe_forget_ds) dy_forget_ds();
            DY.last_mesh = mesh;
        }
    }
    if (vka_nan_on()) vka_nan_draw(mesh ? sh[7]->key : sh[0]->key, fs ? fs->key : 0);
    PT(5);
    int istart = 0; uint32_t i_wv = 0, i_wp = 0; int64_t i_d = 0; vka_span i_ta = {0}, i_aa = {0};
    if (ijoin || (icand && g_ia.valid)) {
        g_sets_dry = 1; int ok = bind_sets(d, sh, &lay, VK_PIPELINE_BIND_POINT_GRAPHICS, NULL); g_sets_dry = 0;
        if (!ok) { if (ijoin) inst_close(); g_skipped++; return; }
        if (ijoin) {
            i_wv = RUN.wv; i_wp = RUN.wp;
            ijoin = !g_dry_pool && inst_cmp(&RUN.base, &i_wv, &i_wp, &i_d, 1) == 2 && i_d >= 0 && !(i_d & 15) && RUN.n < INST_CAP
                    && (VkDeviceSize)i_d + g_w.bi[i_wv].range <= RUN.win_v && (VkDeviceSize)i_d + g_w.bi[i_wp].range <= RUN.win_p;
            if (!ijoin) {   // not the run's draw after all: drawn alone with its own pipeline
                inst_close(); g_inst_falls++;
                vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); DY.pipe = p; g_pd[0].n = 0;
                if (g_pipe_forget_ds) { VB.vin_stale = 1; dy_forget_ds(); }
                if (!sets_push(&lay, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dry_pool)) { g_skipped++; return; }
            }
        } else {   // a run from the last draw drawn alone: the same draw with the object block moved
            istart = !g_dry_pool && p == g_ia.p && DY.pipe == p && vka_enc_total() == g_ia.mark && inst_same_draw(&g_ia, i_ib, i_io, i_it, di, d)
                     && inst_cmp(&g_ia, &i_wv, &i_wp, &i_d, 0) == 2 && !(VI.zero && VI.zb == INST_BIND) && VI.nb < 33 && VI.na < 32;
            vka_shader *vv = istart ? inst_variant(sh[0], g_w.w[i_wv].dstBinding) : NULL, *vp = vv ? inst_variant(sh[1], g_w.w[i_wp].dstBinding) : NULL;
            VkPipeline ip = VK_NULL_HANDLE; VkDeviceSize wv = 0, wp = 0;
            if (vp) { vka_shader *ishv[VKA_NSTAGE]; memcpy(ishv, sh, sizeof ishv); ishv[0] = vv; ishv[1] = vp; ip = vka_gfx_pipeline(ishv, &lay, &k); }
            if (ip) {   // the windows: the block's buffer from the run's first offset, up to 64 KB (the translator's data[4096])
                VkBuffer b; VkDeviceSize o; uint64_t r;
                if (g_w.ad[i_wv] && (r = vka_addr_run(g_w.ad[i_wv], 65536, &b, &o)) && b == g_w.bi[i_wv].buffer && o == g_w.bi[i_wv].offset) wv = (r > 65536 ? 65536 : r) & ~(VkDeviceSize)15;
                if (g_w.ad[i_wp] && (r = vka_addr_run(g_w.ad[i_wp], 65536, &b, &o)) && b == g_w.bi[i_wp].buffer && o == g_w.bi[i_wp].offset) wp = (r > 65536 ? 65536 : r) & ~(VkDeviceSize)15;
                if (wv > V.ub_range) wv = V.ub_range & ~(VkDeviceSize)15; if (wp > V.ub_range) wp = V.ub_range & ~(VkDeviceSize)15;
            }
            istart = ip && wv >= g_w.bi[i_wv].range && wp >= g_w.bi[i_wp].range && inst_snap(&RUN.base, p, i_ib, i_io, i_it, di, d)
                     && vka_scratch(4 * INST_CAP, 16, &i_ta) && vka_scratch(20, 4, &i_aa);
            if (istart) {
                vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, ip); DY.pipe = ip;
                if (g_pipe_forget_ds) { VB.vin_stale = 1; dy_forget_ds(); }
                g_w.bi[i_wv].range = wv; g_w.bi[i_wp].range = wp;
                if (!sets_push(&lay, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dry_pool)) { g_skipped++; return; }
                g_pd[0].n = 0;
                RUN.open = 1; RUN.ipipe = ip; RUN.wv = i_wv; RUN.wp = i_wp; RUN.win_v = wv; RUN.win_p = wp; RUN.n = 1;
                RUN.table = (uint32_t *)i_ta.ptr; RUN.args = (uint32_t *)i_aa.ptr; RUN.table[0] = 0;
            } else if (!sets_push(&lay, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dry_pool)) { g_skipped++; return; }
        }
    } else if (!bind_sets(d, sh, &lay, VK_PIPELINE_BIND_POINT_GRAPHICS, NULL)) { g_skipped++; return; }
    PT(6);
    if (!mesh && !ijoin) {
        if (istart) {   // the run's table as an instance-rate input at INST_LOC
            VI.b[VI.nb++] = (VkVertexInputBindingDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT, NULL, INST_BIND, 4, VK_VERTEX_INPUT_RATE_INSTANCE, 1};
            VI.a[VI.na++] = (VkVertexInputAttributeDescription2EXT){VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT, NULL, INST_LOC, INST_BIND, VK_FORMAT_R32_UINT, 0};
            vin_bind(d); VBC.valid = 0;
            VI.nb--; VI.na--;
            VkDeviceSize tsz = 4 * INST_CAP; vk.vkCmdBindVertexBuffers2(g_cb, INST_BIND, 1, &i_ta.buf, &i_ta.off, &tsz, NULL);
            VB.b[INST_BIND] = i_ta.buf; VB.o[INST_BIND] = i_ta.off; VB.sz[INST_BIND] = tsz;
        } else vin_bind_kept(d);
    }

    VkViewport vp = draw_viewport(d);
    VkRect2D scr = R.area;
    // Clip in guest pixels first. Mapping the already flipped viewport also preserves negative heights.
    if (R.fit.dw) {
        float sx = (float)R.fit.dw / R.fit.w, sy = (float)R.fit.dh / R.fit.h;
        vp.x = R.fit.x + (vp.x - R.fit.x) * sx; vp.width *= sx;
        vp.y = R.fit.y + (vp.y - R.fit.y) * sy; vp.height *= sy;
        scr.extent = (VkExtent2D){R.full_w, R.full_h};
    }
    DY_SET(vp, vp, vk.vkCmdSetViewport(g_cb, 0, 1, &vp));
    if (has_sc && !d->rast_discard) {
        int64_t x0 = sc->x < 0 ? 0 : sc->x, y0 = sc->y < 0 ? 0 : sc->y, x1 = (int64_t)sc->x + sc->w, y1 = (int64_t)sc->y + sc->h;
        if (x1 > scr.extent.width) x1 = scr.extent.width; if (y1 > scr.extent.height) y1 = scr.extent.height;
        if (x1 <= x0 || y1 <= y0) { if (g_rtl_pass && rtl_room()) VLOG("rt log draw %u: fragment %016llx not drawn: empty scissor %d,%d %dx%d", g_rtl_d++, (unsigned long long)(sh[1] ? sh[1]->key : 0), sc->x, sc->y, sc->w, sc->h); return; }   // an empty scissor: nothing drawn
        scr = (VkRect2D){{(int32_t)x0, (int32_t)y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    }
    if (R.fit.dw && !vka_fit_scissor(&R.fit, &scr)) return;
    { int xs = VKA_ENV("DM_VK_XP_SCISSOR", 0);   // experiment (wrong picture): every draw's scissor cut to xs x xs pixels, to split a pass's GPU time into per-pixel and per-draw work
      if (xs > 0) { if (scr.extent.width > (uint32_t)xs) scr.extent.width = (uint32_t)xs; if (scr.extent.height > (uint32_t)xs) scr.extent.height = (uint32_t)xs; } }
    DY_SET(sc, scr, vk.vkCmdSetScissor(g_cb, 0, 1, &scr));
    // Rasterizer and depth / stencil
    DY_SET1(cull, (uint32_t)(d->poly.cull == NVN_FACE_FRONT ? VK_CULL_MODE_FRONT_BIT : d->poly.cull == NVN_FACE_BACK ? VK_CULL_MODE_BACK_BIT : d->poly.cull == NVN_FACE_FRONT_AND_BACK ? VK_CULL_MODE_FRONT_AND_BACK : VK_CULL_MODE_NONE), vk.vkCmdSetCullMode(g_cb, DY.cull));
    DY_SET1(ff, (uint32_t)((d->poly.front == NVN_FRONT_FACE_CCW) != vka_queue_origin_ll() ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE), vk.vkCmdSetFrontFace(g_cb, DY.ff));   // as nvn_mtl.m's winding
    // A mesh pipeline has no input assembly: the topology and primitive restart are not set for it, and set again at the next draw that has them (its pipeline bind may
    // have left them undefined)
    if (mesh) DY.topo = DY.pr = ~0u;
    else DY_SET1(topo, (uint32_t)(topo), vk.vkCmdSetPrimitiveTopology(g_cb, DY.topo));
    int hd = R.df != VK_FORMAT_UNDEFINED, hs = R.sf != VK_FORMAT_UNDEFINED;
    DY_SET1(dt, (uint32_t)(hd && d->ds.dt), vk.vkCmdSetDepthTestEnable(g_cb, DY.dt));
    // Qualcomm 512.676 culls the next pass on another depth image, as if its depth were near, after draws that test a depth image a shader wrote (FragDepth) without
    // writing it. A draw that passes EQUAL writes the depth already there, so writing it changes nothing in the image and keeps the driver right.
    int eq_write = V.qcom_old && R.fragdepth && d->ds.dt && d->ds.df == NVN_DEPTH_FUNC_EQUAL;
    DY_SET1(dw, (uint32_t)(hd && d->ds.dt && (d->ds.dw || eq_write)), vk.vkCmdSetDepthWriteEnable(g_cb, DY.dw));
    uint32_t dfv = eq_relax && d->ds.df == NVN_DEPTH_FUNC_EQUAL ? NVN_DEPTH_FUNC_LEQUAL : d->ds.df;   // mesh_cut
    DY_SET1(dc, (uint32_t)(dfv >= 1 && dfv <= 8 ? (VkCompareOp)(dfv - 1) : VK_COMPARE_OP_ALWAYS), vk.vkCmdSetDepthCompareOp(g_cb, DY.dc));
    // The depth bounds test (SetDepthBounds): a fragment passes when the depth already stored at its sample lies in [lo, hi]. Bounds no stored depth can meet (min above max,
    // out of range, NaN) go to the GPU as (1, 0), which rejects every fragment as the Switch's GPU does, the pixel shader's side effects included; Vulkan takes bounds in
    // [0, 1] only (no VK_EXT_depth_range_unrestricted). Without a depth attachment there is no stored depth and no test. A device without depthBounds ignores the bounds, as before
    { float bb[2]; int kind = hd && V.depth_bounds ? dbnd_resolve(d->dbnd.on, d->dbnd.lo, d->dbnd.hi, bb) : DBND_OFF;
      if (kind == DBND_EMPTY) { bb[0] = 1; bb[1] = 0; }
      static _Atomic int told_;   // what the game asked for, once, when the device cannot test it
      if (hd && !V.depth_bounds && d->dbnd.on && dbnd_resolve(1, d->dbnd.lo, d->dbnd.hi, (float[2]){0}) != DBND_OFF && !atomic_exchange(&told_, 1))
          VLOG("depth bounds (%g, %g) asked for, but the device has no depthBounds feature: the bounds are ignored", d->dbnd.lo, d->dbnd.hi);
      DY_SET1(dbt, (uint32_t)(kind != DBND_OFF), vk.vkCmdSetDepthBoundsTestEnable(g_cb, DY.dbt));
      if (kind != DBND_OFF) DY_SET(dbb, bb, vk.vkCmdSetDepthBounds(g_cb, bb[0], bb[1])); }
    DY_SET1(stt, (uint32_t)(hs && d->ds.st), vk.vkCmdSetStencilTestEnable(g_cb, DY.stt));
    #define SOP(x) ((x) >= 1 && (x) <= 8 ? (VkStencilOp)((x) - 1) : VK_STENCIL_OP_KEEP)
    #define SCMP(x) ((x) >= 1 && (x) <= 8 ? (VkCompareOp)((x) - 1) : VK_COMPARE_OP_ALWAYS)
    { uint32_t so[8] = {SOP(d->ds.fail_f), SOP(d->ds.zpass_f), SOP(d->ds.zfail_f), SCMP(d->ds.sf_f), SOP(d->ds.fail_b), SOP(d->ds.zpass_b), SOP(d->ds.zfail_b), SCMP(d->ds.sf_b)};
      DY_SET(sop, so, (vk.vkCmdSetStencilOp(g_cb, VK_STENCIL_FACE_FRONT_BIT, so[0], so[1], so[2], so[3]), vk.vkCmdSetStencilOp(g_cb, VK_STENCIL_FACE_BACK_BIT, so[4], so[5], so[6], so[7]))); }
    #undef SOP
    #undef SCMP
    { uint32_t sm[6] = {d->st_vmask[0], d->st_vmask[1], d->st_wmask[0], d->st_wmask[1], d->st_ref[0], d->st_ref[1]};
      DY_SET(smask, sm, (vk.vkCmdSetStencilCompareMask(g_cb, VK_STENCIL_FACE_FRONT_BIT, sm[0]), vk.vkCmdSetStencilCompareMask(g_cb, VK_STENCIL_FACE_BACK_BIT, sm[1]),
                         vk.vkCmdSetStencilWriteMask(g_cb, VK_STENCIL_FACE_FRONT_BIT, sm[2]), vk.vkCmdSetStencilWriteMask(g_cb, VK_STENCIL_FACE_BACK_BIT, sm[3]),
                         vk.vkCmdSetStencilReference(g_cb, VK_STENCIL_FACE_FRONT_BIT, sm[4]), vk.vkCmdSetStencilReference(g_cb, VK_STENCIL_FACE_BACK_BIT, sm[5]))); }
    int bias_bit = d->poly.mode == NVN_POLYGON_MODE_POINT ? NVN_POLYGON_OFFSET_ENABLE_POINT : d->poly.mode == NVN_POLYGON_MODE_LINE ? NVN_POLYGON_OFFSET_ENABLE_LINE : NVN_POLYGON_OFFSET_ENABLE_FILL;
    int bias = (d->poly.offset_en & bias_bit) != 0;
    DY_SET1(dbe, (uint32_t)(bias), vk.vkCmdSetDepthBiasEnable(g_cb, DY.dbe));
    { float db[3] = {bias ? d->po.units : 0, bias && V.depth_bias_clamp ? d->po.clamp : 0, bias ? d->po.factor : 0}; DY_SET(db, db, vk.vkCmdSetDepthBias(g_cb, db[0], db[1], db[2])); }
    DY_SET1(rd, (uint32_t)(d->rast_discard != 0), vk.vkCmdSetRasterizerDiscardEnable(g_cb, DY.rd));
    DY_SET(bc, d->blend_color, vk.vkCmdSetBlendConstants(g_cb, d->blend_color));
    if (!DY.valid) vk.vkCmdSetLineWidth(g_cb, 1.0f);
    // The device does not enable primitive restart for list or patch topologies.
    int strip_or_fan = topo == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP || topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
                    || topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN || topo == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY
                    || topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    int restart = di && d->restart.on && strip_or_fan;
    if (restart) { uint32_t all = di->itype == 0 ? 0xff : di->itype == 1 ? 0xffff : 0xffffffffu; if (d->restart.index != all) VRED_ONCE("primitive restart index %#x is not the all-ones index Vulkan restarts at", d->restart.index); }
    if (!mesh) DY_SET1(pr, (uint32_t)(restart), vk.vkCmdSetPrimitiveRestartEnable(g_cb, DY.pr));
    DY.valid = 1;
    // A game's vertex hook (NULL unless a game's host code sets it, dm/host/android/dbfz_aspect.c): it may rewrite the draw's vertices in guest memory before the GPU reads them
    if (vka_vertex_hook && !mesh && sh[0] && d->nattr > 0 && !(di && di->ind) && !(dw && dw->ind))
        vka_vertex_hook(sh[0]->key, d->vbuf[0].address, d->stream[0].stride, di ? di->ibuf : 0, di ? (int)di->itype : -1, di ? di->base_vertex : 0, dw ? (int32_t)dw->first : 0,
                        dw ? (int32_t)dw->count : (int32_t)di->count, DY.vp.width, DY.vp.height < 0 ? -DY.vp.height : DY.vp.height);
    if (vka_vp_adjust.on) {   // the hook's viewport for this draw; the next draw sets its own (DY.vp holds what the GPU has)
        VkViewport v2 = DY.vp; float w = v2.width, h = v2.height;
        float left = w < 0 ? v2.x + w : v2.x, top = h < 0 ? v2.y + h : v2.y, cx = left + vka_vp_adjust.fx * fabsf(w), cy = top + vka_vp_adjust.fy * fabsf(h);
        v2.x = cx + (v2.x - cx) * vka_vp_adjust.kx; v2.width = w * vka_vp_adjust.kx;
        v2.y = cy + (v2.y - cy) * vka_vp_adjust.ky; v2.height = h * vka_vp_adjust.ky;
        DY_SET(vp, v2, vk.vkCmdSetViewport(g_cb, 0, 1, &v2));
        vka_vp_adjust.on = 0;
    }
    if (g_rtl_pass && rtl_room()) {   // DM_VK_RT_LOG: the draw's state
        char cm[200]; size_t cn = 0;
        for (uint32_t i = 0; i < R.ncolor && cn < sizeof cm; i++) if (R.cf[i]) cn += (size_t)snprintf(cm + cn, sizeof cm - cn, " c%u mask %x out %x blend %d(%d,%d,%d/%d,%d,%d)", i, k.att[i].mask,
                                                                                          fs ? fs->fcomp[i] : 0, k.att[i].en, k.att[i].src, k.att[i].dst, k.att[i].op, k.att[i].srca, k.att[i].dsta, k.att[i].opa);
        int32_t cnt = dw ? dw->count : di->count, ins = dw ? dw->instances : di->instances;
        VLOG("rt log draw %u: %s %016llx fragment %016llx prim %d count %d instances %d indirect %#llx; cull %u (NVN %d) front %u (NVN %d) depth test %u write %u op %u clamp %u stencil %u discard %u "
             "alpha func %u; vp %g,%g %gx%g %g-%g sc %d,%d %ux%u;%s", g_rtl_d++, mesh ? "mesh" : "vertex", (unsigned long long)(mesh ? (sh[7] ? sh[7]->key : 0) : sh[0] ? sh[0]->key : 0),
             (unsigned long long)(sh[1] ? sh[1]->key : 0), prim, cnt, ins, (unsigned long long)ind, DY.cull, d->poly.cull, DY.ff, d->poly.front, DY.dt, DY.dw, DY.dc, k.depth_clamp, DY.stt, DY.rd,
             k.alpha_func, DY.vp.x, DY.vp.y, DY.vp.width, DY.vp.height, DY.vp.minDepth, DY.vp.maxDepth, DY.sc.offset.x, DY.sc.offset.y, DY.sc.extent.width, DY.sc.extent.height, cm);
        // Attribute 0 (the position, as these volume boxes use it): format, stream, and for a direct draw of 16- or 32-bit floats the extent of the vertices of its first 256 vertices / indices
        if (!mesh && d->nattr > 0 && rtl_room()) {
            va_st a = d->attr[0]; uint32_t sd = a.stream < 16 ? d->stream[a.stream].stride : 0; uint64_t base = a.stream < 16 ? d->vbuf[a.stream].address : 0;
            int nc = a.fmt == NVN_FORMAT_R32F || a.fmt == NVN_FORMAT_R16F ? 1 : a.fmt == NVN_FORMAT_RG32F || a.fmt == NVN_FORMAT_RG16F ? 2 : a.fmt == NVN_FORMAT_RGB32F || a.fmt == NVN_FORMAT_RGB16F ? 3
                   : a.fmt == NVN_FORMAT_RGBA32F || a.fmt == NVN_FORMAT_RGBA16F ? 4 : 0;
            int half = a.fmt == NVN_FORMAT_R16F || a.fmt == NVN_FORMAT_RG16F || a.fmt == NVN_FORMAT_RGB16F || a.fmt == NVN_FORMAT_RGBA16F;
            float mn[4] = {0}, mx[4] = {0}; int nv = 0; uint32_t raw[2][4] = {{0}};
            if (nc && !ind && base) for (int v = 0; v < cnt && v < 256; v++) {
                uint8_t b[16] = {0}; float f[4] = {0}; int64_t vi = dw ? (int64_t)dw->first + v : -1;
                if (di) {   // an indexed draw: the vertex its v-th index names (u8 / u16 / u32 indices)
                    uint32_t ix = 0; int isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
                    if (!di->ibuf || !cpu_read(di->ibuf + (uint64_t)v * isz, &ix, (size_t)isz)) break;
                    vi = (int64_t)di->base_vertex + ix;
                }
                if (vi < 0 || !cpu_read(base + (uint64_t)vi * sd + a.offset, b, (size_t)nc * (half ? 2 : 4))) break;
                if (v < 2) memcpy(raw[v], b, 16);
                for (int c = 0; c < nc; c++) {
                    if (half) { uint16_t h; memcpy(&h, b + 2 * c, 2); uint32_t sg = (uint32_t)(h >> 15) << 31, e = h >> 10 & 31, m = h & 1023, u;
                                u = e == 0 ? (m ? 0 : sg) : e == 31 ? sg | 0x7f800000 | m << 13 : sg | (e + 112) << 23 | m << 13; memcpy(&f[c], &u, 4);
                                if (e == 0 && m) f[c] = (sg ? -1.f : 1.f) * (float)m / 16777216.f; }
                    else memcpy(&f[c], b + 4 * c, 4);
                    if (!nv || f[c] < mn[c]) mn[c] = f[c]; if (!nv || f[c] > mx[c]) mx[c] = f[c];
                }
                nv++;
            }
            VLOG("rt log draw %u vertices: attribute 0 format %#x offset %u stream %u stride %u buffer %#llx size %#llx first %d (-2 - base vertex when indexed); %d vertices read: min %g %g %g %g max %g %g %g %g; raw %08x %08x %08x %08x | %08x %08x %08x %08x",
                 g_rtl_d - 1, a.fmt, a.offset, a.stream, sd, (unsigned long long)base, (unsigned long long)(a.stream < 16 ? d->vbuf[a.stream].size : 0), dw ? dw->first : di ? -2 - di->base_vertex : -1, nv,
                 mn[0], mn[1], mn[2], mn[3], mx[0], mx[1], mx[2], mx[3], raw[0][0], raw[0][1], raw[0][2], raw[0][3], raw[1][0], raw[1][1], raw[1][2], raw[1][3]);
        }
    }
    if (hd) {   // DM_VK_PARTLOG / DM_VK_ZLOG: the draw's depth state (vka_rp_zstats)
        int zt = (int)DY.dt, zw = (int)DY.dw, op = (int)DY.dc & 7, dir = !zt ? 0 : op == VK_COMPARE_OP_LESS || op == VK_COMPARE_OP_LESS_OR_EQUAL ? 1 : op == VK_COMPARE_OP_GREATER || op == VK_COMPARE_OP_GREATER_OR_EQUAL ? 2 : 0;
        g_zs.nd++; g_zs.nt += zt; g_zs.nw += zw; if (zt) g_zs.op[op]++;
        int flip = dir && g_zdir && dir != g_zdir; if (flip) g_zs.flips++; if (dir) g_zdir = dir;
        if (zw && (op == VK_COMPARE_OP_ALWAYS || op == VK_COMPARE_OP_NOT_EQUAL)) g_zs.naw++;
        g_zs.ns += DY.stt != 0; g_zs.nb += DY.dbe != 0; g_zs.nrd += DY.rd != 0;
        if (g_zlog_pass && zlog_room())
            VLOG("zlog draw %u of the part in pass %llu: test %d write %d op %d%s stencil %u bias %u (%g %g %g) discard %u cull %u %s %016llx/%016llx vp %g,%g %gx%g %g-%g sc %d,%d %ux%u", g_zpart_d, (unsigned long long)vka_n_rp,
                 zt, zw, op, flip ? " FLIP" : "", DY.stt, DY.dbe, DY.db[0], DY.db[1], DY.db[2], DY.rd, DY.cull, mesh ? "mesh" : "vertex", (unsigned long long)(mesh ? (sh[7] ? sh[7]->key : 0) : sh[0] ? sh[0]->key : 0),
                 (unsigned long long)(sh[1] ? sh[1]->key : 0), DY.vp.x, DY.vp.y, DY.vp.width, DY.vp.height, DY.vp.minDepth, DY.vp.maxDepth, DY.sc.offset.x, DY.sc.offset.y, DY.sc.extent.width, DY.sc.extent.height);
    }
    g_zpart_d++;
    vka_oq_draw();   // counting samples passed: the pass's first draw (or the first after a report, a reset or a clear) begins an occlusion query

    PT(7);
    if (g_fs_sub) g_sub_drawn = 1;   // (prepass_draw: its depth reached the draw)
    vka_fgui_draw(sh[1] ? sh[1]->key : 0, R.nci ? R.cim[0] : NULL);   // the pre-UI pass and the UI composite (vka_fgui.c)
    vka_fgui_draw_log(mesh ? 0 : sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0, R.nci && R.cim[0] ? R.cim[0]->serial : 0);   // DM_FG_UI_T2T_LOG
    // The draw
    uint32_t inst = (uint32_t)((dw ? dw->instances : di->instances) > 0 ? (dw ? dw->instances : di->instances) : 1), binst = d->b.base_instance;
    if (vka_gp_active) vka_gp_note(mesh ? 'm' : 'v', mesh ? sh[7]->key : sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0, mesh ? (ind ? 0 : (uint64_t)dw->count) : (uint64_t)(dw ? dw->count : di->count) * inst);
    // DM_VK_GPUPROF_PSTATS: the draw call inside a pipeline statistics query of the profiled frame (vka_gprof.c)
    #define PSQ(call) do { int q_ = vka_gp_active ? vka_gp_draw_begin(g_cb, sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0, (uint32_t)(vp.width < 0 ? -vp.width : vp.width), \
                                                                    (uint32_t)(vp.height < 0 ? -vp.height : vp.height), \
                                                                    di ? di->ibuf : 0, (uint32_t)(di ? di->count : dw->count), di ? di->base_vertex : dw->first, vp.x) : -1; call; vka_gp_draw_end(g_cb, q_); } while (0)
    if (memu_e) {   // through compute: the record's arguments, which the batch's passes wrote (vka_memu_draw.inc)
        VkDeviceSize ro = MB.rec.off + ((VkDeviceSize)memu_e->rec * VKA_MEMU_REC_WORDS + VKA_MEMU_R_DRAW) * 4;
        if (memu_e->indexed) { ib_bind(MB.arena, 0, VK_INDEX_TYPE_UINT32); vk.vkCmdDrawIndexedIndirect(g_cb, MB.rec.buf, ro, 1, 20); }
        else vk.vkCmdDrawIndirect(g_cb, MB.rec.buf, ro, 1, 16);
    } else if (mesh) {   // count workgroups of the task shader, or of the mesh shader without one (the device's limit per dimension: maxTaskWorkGroupCount / maxMeshWorkGroupCount, 65535 on the Adreno 840)
        if (ind) {
            VkBuffer b; VkDeviceSize o;
            if (!vka_mdx_args(ind, &b, &o)) SKIPD(VKS_GUESTMEM, "indirect mesh draw record at %#llx not in placed guest RAM, or its {count, 1, 1} copy not made: skipped", (unsigned long long)ind);
            if (vk.vkCmdDrawMeshTasksIndirectEXT) vk.vkCmdDrawMeshTasksIndirectEXT(g_cb, b, o, 1, 12);
            else SKIPD(VKS_FEATURE, "vkCmdDrawMeshTasksIndirectEXT not available: skipped");
        } else {
            static uint32_t largest; if ((uint32_t)dw->count > largest) { largest = (uint32_t)dw->count; static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VLOG("mesh draw: largest so far %u workgroups (task %016llx mesh %016llx)", largest, sh[6] ? (unsigned long long)sh[6]->key : 0ull, (unsigned long long)sh[7]->key); }
            uint32_t maxg = sh[6] ? V.task_groups : V.mesh_groups;
            if ((uint32_t)dw->count > maxg) SKIPD(VKS_FEATURE, "mesh draw of %d workgroups: more than the device's %u in one dimension; skipped", dw->count, maxg);
            vk.vkCmdDrawMeshTasksEXT(g_cb, (uint32_t)dw->count, 1, 1);
        }
    } else if (expand) {   // quads or a line loop: indirect quads converted by compute (qdx), direct on the CPU
        if (expand == 1 && ind && dw && !dw->mdi_cnt) {
            VkBuffer qb; VkDeviceSize qo; VkBuffer qib = vka_qdx_ib();
            if (!qib || !vka_qdx_args(ind, &qb, &qo)) SKIP("indirect quad draw at %#llx not prepared: skipped", (unsigned long long)ind);
            ib_bind(qib, 0, VK_INDEX_TYPE_UINT32);
            vk.vkCmdDrawIndexedIndirect(g_cb, qb, qo, 1, 20);
        } else {
            int32_t n = dw ? dw->count : di->count;
            if (n <= 0) return;
            uint32_t count = (uint32_t)n, *src = NULL;
            uint32_t nout = expand == 1 ? count / 4 * 6 : expand == 3 ? vka_quad_strip_capacity(count) : count + 1;
            // Reject incomplete or unrepresentable strips before copying the index buffer.
            if (!nout) return;
            if (di && !(src = read_indices(di->ibuf, di->itype, count))) SKIP("indices at %#llx are not readable: the draw is skipped", (unsigned long long)di->ibuf);
            vka_span s;
            if (!vka_scratch(4 * (VkDeviceSize)nout, 4, &s)) { free(src); return; }
            uint32_t *o = (uint32_t *)s.ptr, base = dw ? (uint32_t)dw->first : 0;
            #define IX(i) (src ? src[i] : base + (i))
            if (expand == 1) for (uint32_t q = 0; q < count / 4; q++) { static const uint8_t t[6] = {0, 1, 2, 0, 2, 3}; for (int j = 0; j < 6; j++) o[6 * q + j] = IX(4 * q + t[j]); }
            else if (expand == 3) nout = vka_quad_strip(o, src, base, count, d->restart.on, d->restart.index);
            else { for (uint32_t i = 0; i < count; i++) o[i] = IX(i); o[count] = IX(0); }
            #undef IX
            free(src);
            ib_bind(s.buf, s.off, VK_INDEX_TYPE_UINT32);
            vk.vkCmdDrawIndexed(g_cb, nout, inst, 0, di ? di->base_vertex : 0, binst);
        }
    } else if (dw) {
        if (ind) { VkBuffer b, cb; VkDeviceSize o, co; if (ind_peek(sh, ind, mdi, mdi_n, mdi_st, 0)) { g_skipped++; return; }
                   VRED_ONCE("indirect draws: outside vertex shaders, the driver segment's base instance (c0 + 0x644) reads the record's, not the GPU's");
                   if (mdi_n) { if (mdi_ranges(ind, mdi, mdi_n, mdi_st, 16, &b, &o, &cb, &co)) vk.vkCmdDrawIndirectCount(g_cb, b, o, cb, co, mdi_n, mdi_st); else mdi_cpu(0, ind, mdi, mdi_n, mdi_st); }
                   else { int bc = vka_tf_bytecount(g_cb, dw->xfb, ind, inst, 0, tfc);   // a DrawTransformFeedback draw at a geometry capture's control + 16: by its byte count, or nothing (vka_tf.c)
                          if (bc < 0) return;
                          if (!bc) {
                              if (!addr_need(ind, 16, &b, &o, "indirect draw arguments") || (o & 3)) SKIPD(VKS_GUESTMEM, "indirect draw arguments at %#llx are not in placed guest RAM: skipped", (unsigned long long)ind);
                              if (tfc) vka_tf_begin(g_cb);
                              PSQ(vk.vkCmdDrawIndirect(g_cb, b, o, 1, 16));
                              if (tfc) vka_tf_end(g_cb); } } }
        else {
            if (tfc) vka_tf_begin(g_cb);
            PSQ(vk.vkCmdDraw(g_cb, (uint32_t)dw->count, inst, (uint32_t)dw->first, binst));
            if (tfc) vka_tf_end(g_cb);
        }
    } else if (list_restart) {
        if (di->count <= 0) return;
        uint32_t count = (uint32_t)di->count;
        uint32_t max_index = di->itype == 0 ? UINT8_MAX : di->itype == 1 ? UINT16_MAX : UINT32_MAX;
        uint32_t plain_count = vka_tri_list_plain_count(count, d->restart.index, max_index);
        size_t width = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
        VkBuffer ib;
        VkDeviceSize io;
        VkIndexType it = VK_INDEX_TYPE_UINT32;
        if (plain_count && (width != 1 || V.idx8)
            && addr_need(di->ibuf, width * (uint64_t)count, &ib, &io, "an index buffer") && io % width == 0) {
            count = plain_count;
            it = width == 1 ? VK_INDEX_TYPE_UINT8 : VK_INDEX_TYPE_UINT16;
        } else {
            uint32_t *indices = read_indices(di->ibuf, di->itype, count);
            if (!indices) SKIPD(VKS_GUESTMEM, "triangle-list restart indices at %#llx are not readable: skipped", (unsigned long long)di->ibuf);
            count = vka_tri_list_restart(indices, count, d->restart.index);
            if (count) {
                VkDeviceSize bytes = (VkDeviceSize)count * sizeof *indices;
                vka_span scratch;
                if (!vka_scratch(bytes, 4, &scratch)) { free(indices); return; }
                memcpy(scratch.ptr, indices, bytes);
                ib = scratch.buf; io = scratch.off;
            }
            free(indices);
        }
        if (count) {
            ib_bind(ib, io, it);
            if (tfc) vka_tf_begin(g_cb);
            PSQ(vk.vkCmdDrawIndexed(g_cb, count, inst, 0, di->base_vertex, binst));
            if (tfc) vka_tf_end(g_cb);
        }
    } else {
        VkBuffer ib; VkDeviceSize io; VkIndexType it = di->itype == 0 ? VK_INDEX_TYPE_UINT8 : di->itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
        size_t isz = di->itype == 0 ? 1 : di->itype == 1 ? 2 : 4;
        if (it == VK_INDEX_TYPE_UINT8 && !V.idx8) {   // 8-bit indices on a device without them: widened on the CPU
            if (ind) SKIPD(VKS_FEATURE, "an indirect draw of 8-bit indices on a device without them: skipped");
            uint32_t *src = read_indices(di->ibuf, 0, (uint32_t)di->count); vka_span s;
            if (!src || !vka_scratch(2 * (VkDeviceSize)di->count + 4, 4, &s)) { free(src); SKIP("8-bit indices at %#llx not readable: skipped", (unsigned long long)di->ibuf); }
            for (int i = 0; i < di->count; i++) ((uint16_t *)s.ptr)[i] = (uint16_t)src[i];
            free(src); ib = s.buf; io = s.off; it = VK_INDEX_TYPE_UINT16;
            if (restart) VRED_ONCE("primitive restart with widened 8-bit indices");
        } else if (ijoin) {   // the run's next object: its offset in the table, one more instance; nothing recorded unless something was since the run's last draw
            if (vka_enc_total() == RUN.mark) { RUN.table[RUN.n++] = (uint32_t)(i_d / 16); RUN.args[1] = RUN.n; g_inst_joined++; g_draws++; inst_fast_arm(d, rt, has_rt, sc, has_sc, di, 0); PT(8); return; }
            inst_close(); g_inst_falls++;   // (a dynamic state was set for it): drawn alone after all
            vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); DY.pipe = p; g_pd[0].n = 0;
            if (g_pipe_forget_ds) VB.vin_stale = 1;
            vin_bind(d); VBC.valid = 0;
            if (!sets_push(&lay, VK_PIPELINE_BIND_POINT_GRAPHICS, 0)) { g_skipped++; return; }
            ijoin = 0; ib = i_ib; io = i_io; it = i_it;
        } else if (!addr_need(di->ibuf, ind ? isz : isz * (uint64_t)(di->count > 0 ? di->count : 1), &ib, &io, "an index buffer") || io % isz) SKIPD(VKS_GUESTMEM, "index buffer at %#llx is not in placed guest RAM: skipped", (unsigned long long)di->ibuf);
        ib_bind(ib, io, it);
        if (ind) { VkBuffer b, cb; VkDeviceSize o, co; if (ind_peek(sh, ind, mdi, mdi_n, mdi_st, 1)) { g_skipped++; return; }
                   if (mdi_n) { if (mdi_ranges(ind, mdi, mdi_n, mdi_st, 20, &b, &o, &cb, &co)) vk.vkCmdDrawIndexedIndirectCount(g_cb, b, o, cb, co, mdi_n, mdi_st); else mdi_cpu(1, ind, mdi, mdi_n, mdi_st); }
                   else { if (!addr_need(ind, 20, &b, &o, "indirect draw arguments") || (o & 3)) SKIPD(VKS_GUESTMEM, "indirect draw arguments at %#llx are not in placed guest RAM: skipped", (unsigned long long)ind);
                          PSQ(vk.vkCmdDrawIndexedIndirect(g_cb, b, o, 1, 20)); } }
        else if (istart) {   // the run's first draw: indirect, its instance count raised by the draws that join
            RUN.args[0] = (uint32_t)di->count; RUN.args[1] = 1; RUN.args[2] = 0; RUN.args[3] = (uint32_t)di->base_vertex; RUN.args[4] = 0;
            vk.vkCmdDrawIndexedIndirect(g_cb, i_aa.buf, i_aa.off, 1, 20); RUN.mark = vka_enc_total(); g_inst_runs++;
            inst_fast_arm(d, rt, has_rt, sc, has_sc, di, 1);
        } else {
            if (tfc) vka_tf_begin(g_cb);
            PSQ(vk.vkCmdDrawIndexed(g_cb, (uint32_t)di->count, inst, 0, di->base_vertex, binst));
            if (tfc) vka_tf_end(g_cb);
        }
    }
    #undef PSQ
    g_draws++;
    if (icand && !istart && !RUN.open) { if (inst_snap(&g_ia, p, i_ib, i_io, i_it, di, d)) g_ia.mark = vka_enc_total(); } else g_ia.valid = 0;   // a run may start from this draw
    PT(8);
    if (vka_nan_on() >= 2 && vka_nan_split(R.cim, R.nci)) vka_rp_end();   // DM_VK_NANSCAN=2: a scan inside the game's pass
}

int dm_sdk_ounce(void);
static int g_nvn2 = -1;
void vka_set_nvn2(int on) { g_nvn2 = on != 0; }
int vka_nvn2(void) { if (g_nvn2 < 0) g_nvn2 = dm_sdk_ounce(); return g_nvn2; }   // first called at a dispatch or a capture, after the modules are loaded
int vka_is_ndve_key(uint64_t k) {
    switch (k) {
        case 0xc2fc2ddd604c25e7ull: case 0x4f41ccf24f163e0dull: case 0xba079f68ae288dbaull:
        case 0xa8b4fb48fee0ccf8ull: case 0xe2eebd7ba18fe35full: case 0xe6be82d835fbe4d3ull:
        case 0x9442573ee4ace011ull: case 0x0a56002cdc7e1fceull: case 0xd15370a382630d4eull:
        case 0x7f7ff0f36b54d90full: case 0x5a7d69b067a7f011ull: case 0x329e4b0f0b3f2bc6ull:
        case 0x7653fe5f6ef0b2f2ull: case 0xb6e34b46dea44278ull: case 0x3f18f89630c05813ull:
        case 0x539ad3b353758de0ull: case 0xd72077c4b6cc264full: case 0xab9a92b55950ec02ull:
        case 0xc41f451b88a050f6ull: case 0x55ee6dc89a2b64e2ull: case 0x49dff010b9832251ull:
        case 0x8e98d86c0e4a7b53ull:
            return 1;
        default:
            return 0;
    }
}
// A compute shader's float storage images bound to textures viewed in an integer format (Ocarina of Time packs RGB9E5 and R11G11B10 texels into integer bits and stores them
// through R32_UINT texture views, agl_ndsr_vr_light a335c1db6270c355): on the Switch the shader's registers are written as the bound format's integers, bit for bit. The
// translator types such an image float (its format is not in the shader facts), and a float view of the same size in its place (vka_tex.c class_twin) converts the bits as
// floats. So the dispatch uses a pipeline whose module has those images retyped to the texture's class (vka_shader_img_module), and their records ask for views of that class.
// From the walk (walk_all, just before). The dispatch's one pipeline: the retyped one when some image is retyped, else (or when the retyped module cannot be made) the base
// one; VK_NULL_HANDLE while the one it needs is made in the background (vka_pso_wait set: the caller skips the dispatch). Only that pipeline is asked for: until 2026-11-19
// the base pipeline was obtained first and the retyped one after it, so a dispatch with retyped images had its base pipeline made too, never dispatched, and on the
// frame path (DM_VK_CS_ASYNC) its retyped pipeline was queued only once the base one was there: two compiles in a row before a first-use effect showed (Pokemon Pokopia on
// Turnip v32: 4fb03a033366f0b2 1196 ms, then 1183 ms). DM_VK_IMG_RETYPE=0: never retyped (the class twin views, as before)
// Buffer textures bound as texel buffers (vka_tbuf.c) too: their views are of the texture's own format, so a float image over an R32_UINT one read the counts it holds converted
// (Orbitals: Unreal's Niagara draw-argument compute 742f0130cd7af9e4 read a particle count of 75 from its RWBuffer<uint> as 0x37160000, 75 x 2^-23, and wrote that as the
// instance count of an indexed indirect draw: 924 million quads, a GPU timeout seconds into the first area)
static VkPipeline cs_pipe(vka_shader *cs, const vka_layout *lay, int may_skip) {
    uint64_t um = 0, sm = 0, fm = 0; vka_res *r = g_wk.r[5];
    if (VKA_ENV("DM_VK_IMG_RETYPE", 1)) {
        for (int i = 0; i < g_wk.n[5]; i++) {
            int img = r[i].what == VKA_R_IMG && (r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER);
            int tex = r[i].what == VKA_R_TEX && (r[i].desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || r[i].desc == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE
                                                 || r[i].desc == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER);   // (a texture: its fetches and samples)
            if (!(img || tex) || r[i].binding >= 64 || (r[i].dim & (DMSH_VK_DIM_SINT | DMSH_VK_DIM_UINT))) continue;
            int c = r[i].tid ? vka_tex_id_class_rec(r[i].tid) : 0; uint64_t bit = 1ull << r[i].binding;
            if (r[i].elem) c = 0;   // (an array binding keeps its float type)
            if (c == 1) um |= bit; else if (c == 2) sm |= bit; else fm |= bit;
        }
        uint64_t mixed = (um & sm) | ((um | sm) & fm); um &= ~mixed; sm &= ~mixed;   // (an array binding with elements of more than one class keeps its float type)
    }
    if (um | sm) {
        VkPipeline q = vka_cs_pipeline_img(cs, lay, um, sm, may_skip);
        if (q) {
            for (int i = 0; i < g_wk.n[5]; i++) if ((r[i].what == VKA_R_IMG || r[i].what == VKA_R_TEX) && r[i].binding < 64 && ((um | sm) >> r[i].binding & 1)) r[i].dim |= um >> r[i].binding & 1 ? DMSH_VK_DIM_UINT : DMSH_VK_DIM_SINT;
            return q;
        }
        if (vka_pso_wait) return VK_NULL_HANDLE;   // being made in the background: the dispatch skipped, not run with the base pipeline
    }
    return may_skip ? vka_cs_pipeline_frame(cs, lay) : vka_cs_pipeline(cs, lay);   // (VK_NULL_HANDLE while being made in the background, DM_VK_CS_ASYNC: the dispatch skipped)
}
// ---------- FSR 1 in place of a game's neural upscaler (DM_VK_NDSR) ----------
// AMD's EASU (and RCAS, DM_VK_NDSR_SHARP) as compute passes from the upscaler's input texture to its output image (vka_ndsr_fsr.h, dm/gfx/vk_android/fsr/): edge-adaptive
// instead of the stretch's bilinear blit, for a fraction of the emulated network's GPU time. With RCAS the EASU pass writes the replay's own RGBA16F intermediate image of the
// output's size and RCAS writes the output. The output (B10G11R11) is stored as floats where the format has storage use, else as its packed words through an R32_UINT view
// (Qualcomm's driver: no B10G11R11 storage). sq: the input holds sqrt(colour) (agl's light upscaler): the passes run on it and the last one squares. kernel: 0 EASU (with RCAS),
// 1 a bilinear sample, 2 the nearest texel. 0 = not done (no push descriptors, another output format, no view): the caller blits or lets the network run
#ifdef __ANDROID__
#include <ndsr/vka_ndsr_fsr.h>
#include <ndsr/vka_ndsr_sgsr.h>
#else
#include "vka_ndsr_fsr.h"
#include "vka_ndsr_sgsr.h"
#endif
// The passes' interface (fsr/ndsr_out.h NDSR_ABI), which ndsr_spv.py writes into each generated header (VKA_NDSR_FSR_ABI, VKA_NDSR_SGSR_ABI): 2, the network's rectangles
// (ndsr_rects) and RGBA8 outputs, push constants of NF_PC words; 1 (headers made before it, which have no such define), whole textures and B10G11R11 outputs only, 72
// bytes. The host code takes the headers' interface, so the rectangles and RGBA8 come on together with the passes that read them once the headers are regenerated. Headers
// of two interfaces (one regenerated, the other not) would run passes with push constants of the other size: NDSR_ABI_MIXED, and the stand-ins stay off (the network runs)
#ifndef VKA_NDSR_FSR_ABI
#define VKA_NDSR_FSR_ABI 1
#endif
#ifndef VKA_NDSR_SGSR_ABI
#define VKA_NDSR_SGSR_ABI 1
#endif
#if VKA_NDSR_FSR_ABI != VKA_NDSR_SGSR_ABI
#warning "vka_ndsr_fsr.h and vka_ndsr_sgsr.h are of different interfaces: run dm/gfx/vk_android/ndsr_spv.py to regenerate both; the NDSR stand-ins stay off"
#define NDSR_ABI_MIXED 1
#define NDSR_RECTS 0
#else
#define NDSR_ABI_MIXED 0
#define NDSR_RECTS (VKA_NDSR_FSR_ABI >= 2)
#endif
enum { NF_EASU, NF_EASU_MID, NF_EASU_PACKED, NF_RCAS, NF_RCAS_PACKED, NF_EASU_RGBA8, NF_RCAS_RGBA8, NF_EASU_RGB10, NF_RCAS_RGB10, NF_N };
// The passes' push constants, 24 words: EASU / RCAS: con0..con3 (16), the size of the output rectangle (2), its origin in the output (2), the input rectangle (4, floats:
// origin and size in input texels, inside which every tap stays: fsr/ndsr_crop.h); SGSR: ViewportInfo (4), size (2), origin (2), the input rectangle (4). Interface 1: 18 words
#define NF_PC 24
#define NF_PC_BYTES (NDSR_RECTS ? NF_PC * 4 : 72)
// How the output is stored (ndsr_out.h): floats into B10G11R11, its packed words through an R32_UINT view, or RGBA8; -1: an output no pass can store
enum { NS_FLOAT, NS_PACKED, NS_RGBA8, NS_RGB10, NS_COUNT };
static int ns_store(VkFormat fb) {
    static int st_ok = -1;
#ifdef __ANDROID__
    if (fb == VK_FORMAT_A2B10G10R10_UNORM_PACK32) {
        static int rgb_ok = -1;
        if (rgb_ok < 0) {
            VkFormatProperties fp; VkPhysicalDeviceFeatures pf;
            vk.vkGetPhysicalDeviceFormatProperties(V.pd, fb, &fp);
            vk.vkGetPhysicalDeviceFeatures(V.pd, &pf);
            rgb_ok = pf.shaderStorageImageExtendedFormats && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
        }
        return rgb_ok ? NS_RGB10 : -1;
    }
#endif
    if (fb == VK_FORMAT_R8G8B8A8_UNORM) return NDSR_RECTS ? NS_RGBA8 : -1;   // (storage use is required of RGBA8 by Vulkan; the passes of interface 2)
    if (fb != VK_FORMAT_B10G11R11_UFLOAT_PACK32) return -1;
    if (st_ok < 0) { VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, fb, &fp); st_ok = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
                     VLOG("NDSR FSR: B10G11R11 %s", st_ok ? "has storage use here: stored as floats" : "has no storage use here: stored as packed words through an R32_UINT view"); }
    return st_ok ? NS_FLOAT : NS_PACKED;
}
// The network's rectangles, from its pushed constants (ndsr_iface: the push bank): words 0-3 the input's x0, y0, x1, y1 and words 4-7 the output's, inclusive integers.
// Xenoblade Chronicles X: Definitive Edition: 0 0 959 539 | 0 0 1919 1079, the 1080p crop of its 3840x2160 window texture, which the whole texture's scale stretched over.
// r: input x, y, w, h, output x, y, w, h. Taken when both lie inside their textures, else (and with DM_VK_NDSR_RECT=0, live) the whole textures, as before
static void ndsr_rects(const vka_dstate *d, const vka_img *a, const vka_img *b, int r[8]) {
    int32_t w[8]; memcpy(w, d->b.push[1], sizeof w);
    int ok = w[0] >= 0 && w[1] >= 0 && w[0] <= w[2] && w[1] <= w[3] && (uint32_t)w[2] < a->w && (uint32_t)w[3] < a->h
          && w[4] >= 0 && w[5] >= 0 && w[4] <= w[6] && w[5] <= w[7] && (uint32_t)w[6] < b->w && (uint32_t)w[7] < b->h;
    if (NDSR_RECTS && ok && VKA_ENV("DM_VK_NDSR_RECT", 1)) { r[0] = w[0]; r[1] = w[1]; r[2] = w[2] - w[0] + 1; r[3] = w[3] - w[1] + 1; r[4] = w[4]; r[5] = w[5]; r[6] = w[6] - w[4] + 1; r[7] = w[7] - w[5] + 1; }
    else { r[0] = r[1] = r[4] = r[5] = 0; r[2] = (int)a->w; r[3] = (int)a->h; r[6] = (int)b->w; r[7] = (int)b->h; }
}
static struct { int state, push; VkDescriptorSetLayout dsl; VkPipelineLayout lay; VkSampler samp; VkPipeline p[NF_N][2][3]; signed char bad[NF_N][2][3];
                VkImage mid; VkDeviceMemory mem; VkImageView mv; uint32_t mw, mh; } g_nf;
static void nf_mid_free(void *p) { VkImage *a = p; vk.vkDestroyImageView(V.dev, (VkImageView)(uintptr_t)a[1], NULL); vk.vkDestroyImage(V.dev, a[0], NULL); vk.vkFreeMemory(V.dev, (VkDeviceMemory)(uintptr_t)a[2], NULL); free(p); }
static int nf_ready(void) {
    if (g_nf.state) return g_nf.state > 0;
    g_nf.state = -1;
    g_nf.push = vka_push_draw_for(2);
    VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = g_nf.push ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0, .bindingCount = 2, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, NF_PC_BYTES};
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f};
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_nf.dsl);
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_nf.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_nf.lay);
    if (!r) r = vk.vkCreateSampler(V.dev, &si, NULL, &g_nf.samp);
    if (r) { VRED("NDSR FSR: layouts %d: the stretch instead", r); return 0; }
    g_nf.state = 1; return 1;
}
static VkPipeline nf_pipe(int which, int sq, int kernel) {   // made at first use, by module, input encoding and kernel (specialization constants 0 and 1)
    VkPipeline *out = &g_nf.p[which][sq][kernel];
    if (*out || g_nf.bad[which][sq][kernel]) return *out;
#define NF_MODULE(name) {vka_ndsr_##name, sizeof vka_ndsr_##name}
    static const struct { const uint32_t *code; size_t size; } modules[NF_N] = {
        NF_MODULE(easu), NF_MODULE(easu_mid), NF_MODULE(easu_packed), NF_MODULE(rcas), NF_MODULE(rcas_packed),
#if NDSR_RECTS
        NF_MODULE(easu_rgba8), NF_MODULE(rcas_rgba8),
#ifdef __ANDROID__
        NF_MODULE(easu_rgb10), NF_MODULE(rcas_rgb10),
#endif
#endif
    };
#undef NF_MODULE
    if (!modules[which].code) return VK_NULL_HANDLE;
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = modules[which].size, .pCode = modules[which].code}; VkShaderModule m = VK_NULL_HANDLE;
    VkResult r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
    uint32_t sv[2] = {(uint32_t)sq, (uint32_t)kernel}; VkSpecializationMapEntry se[2] = {{0, 0, 4}, {1, 4, 4}};   // (RCAS has no constant 1: an entry for an absent ID is allowed)
    VkSpecializationInfo spi = {2, se, sizeof sv, sv};
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                      .module = m, .pName = "main", .pSpecializationInfo = &spi}, .layout = g_nf.lay};
    if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, out);
    if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
    if (r) { *out = VK_NULL_HANDLE; g_nf.bad[which][sq][kernel] = 1; VRED("NDSR FSR: pipeline %d (input %s, kernel %d): %d", which, sq ? "sqrt" : "linear", kernel, r); }
    return *out;
}
static int nf_mid(uint32_t w, uint32_t h) {   // the intermediate image for RCAS (RGBA16F, storage and sampled, kept in GENERAL); the old one goes once the GPU is past it
    if (g_nf.mid && g_nf.mw == w && g_nf.mh == h) return 1;
    if (g_nf.mid) { VkImage *a = malloc(3 * sizeof *a); if (a) { a[0] = g_nf.mid; a[1] = (VkImage)(uintptr_t)g_nf.mv; a[2] = (VkImage)(uintptr_t)g_nf.mem; vka_after(vka_exec_cur_fence(), nf_mid_free, a); } }
    g_nf.mid = VK_NULL_HANDLE; g_nf.mv = VK_NULL_HANDLE; g_nf.mem = VK_NULL_HANDLE; g_nf.mw = g_nf.mh = 0;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R16G16B16A16_SFLOAT, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &g_nf.mid);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, g_nf.mid, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &g_nf.mem);
    if (!r) r = vk.vkBindImageMemory(V.dev, g_nf.mid, g_nf.mem, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_nf.mid, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R16G16B16A16_SFLOAT,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!r) r = vk.vkCreateImageView(V.dev, &vi, NULL, &g_nf.mv);
    if (r) { VRED_ONCE("NDSR FSR: intermediate image %ux%u: %d; sharpening off", w, h, r); return 0; }
    vka_img_barrier(g_cb, g_nf.mid, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    g_nf.mw = w; g_nf.mh = h; return 1;
}
static uint32_t nf_bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static int nf_pass(VkPipeline pipe, VkImageView src, VkImageLayout ls, VkImageView dst, VkImageLayout ld, const uint32_t pc[NF_PC], uint32_t w, uint32_t h) {
    VkDescriptorImageInfo ii[2] = {{g_nf.samp, src, ls}, {VK_NULL_HANDLE, dst, ld}};
    VkWriteDescriptorSet wr[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[0]},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &ii[1]}};
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    if (!vka_sub_bind_set0(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_nf.lay, g_nf.dsl, g_nf.push, 2, wr)) return 0;
    vk.vkCmdPushConstants(g_cb, g_nf.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, NF_PC_BYTES, pc);
    vk.vkCmdDispatch(g_cb, (w + 7) / 8, (h + 7) / 8, 1);
    return 1;
}
int vka_ndsr_abi(void) { return NDSR_ABI_MIXED ? 0 : VKA_NDSR_FSR_ABI; }   // the stand-ins' interface in this build, 0 mixed headers (vka_fgui.c fg_ui_src ndsr)
static int ndsr_fsr(int tin, int tout, vka_img *a, vka_img *b, VkFormat fb, int sq, int kernel, const int rc[8]) {   // fb: the output texture's format (vka_tex_id_vkfmt); rc: ndsr_rects
    int ns = ns_store(fb);
    if (!nf_ready() || ns < 0 || !(a->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) return 0;
    VkImageLayout la = VK_IMAGE_LAYOUT_GENERAL, lb = VK_IMAGE_LAYOUT_GENERAL;
    VkImageView va = vka_tex_id_view_rec(tin, g_cb, 1, 0, &la);   // dim 1: 2D; sampled
    int packed = ns == NS_PACKED;
    uint32_t ow = (uint32_t)rc[6], oh = (uint32_t)rc[7];
    VkImageView vb = packed ? vka_tex_id_view_bits(tout, g_cb, &lb) : vka_tex_id_view_rec(tout, g_cb, 1, 1, &lb);   // (a storage view: the image gains storage use if it had none)
    if (!va || !vb) { VRED_ONCE("NDSR FSR: no %s view (texture IDs %d -> %d)", va ? "output" : "input", tin, tout); return 0; }
    float sharp = VKA_ENVF("DM_VK_NDSR_SHARP", 0.25);   // RCAS's sharpness in stops (0 = the most, AMD's default 0.25); below 0: no RCAS
    int rcas = kernel == 0 && sharp >= 0 && nf_mid(ow, oh);
    VkPipeline p1 = nf_pipe(rcas ? NF_EASU_MID : ns == NS_RGB10 ? NF_EASU_RGB10 : ns == NS_RGBA8 ? NF_EASU_RGBA8 : packed ? NF_EASU_PACKED : NF_EASU, rcas ? 0 : sq, kernel),
               p2 = rcas ? nf_pipe(ns == NS_RGB10 ? NF_RCAS_RGB10 : ns == NS_RGBA8 ? NF_RCAS_RGBA8 : packed ? NF_RCAS_PACKED : NF_RCAS, sq, 0) : VK_NULL_HANDLE;
    if (!p1 || (rcas && !p2)) return 0;
    float sx = (float)rc[2] / ow, sy = (float)rc[3] / oh, rw = 1.0f / a->w, rh = 1.0f / a->h;
    // AMD's FsrEasuConOffset: the input rectangle (its size the viewport, its origin the offset) of the input texture onto the output rectangle
    float easu[16] = {sx, sy, 0.5f * sx - 0.5f + rc[0], 0.5f * sy - 0.5f + rc[1], rw, rh, rw, -rh, -rw, 2 * rh, rw, 2 * rh, 0, 4 * rh, 0, 0};
    uint32_t pc[NF_PC] = {0}; for (int i = 0; i < 16; i++) pc[i] = nf_bits(easu[i]);
    pc[16] = ow; pc[17] = oh; pc[18] = rcas ? 0 : (uint32_t)rc[4]; pc[19] = rcas ? 0 : (uint32_t)rc[5];
    for (int i = 0; i < 4; i++) pc[20 + i] = nf_bits((float)rc[i]);   // the input rectangle: the bilinear and nearest kernels' origin, and every kernel's taps (ndsr_crop.h)
    vka_barrier(g_cb);
    if (!nf_pass(p1, va, la, rcas ? g_nf.mv : vb, rcas ? VK_IMAGE_LAYOUT_GENERAL : lb, pc, ow, oh)) return 0;
    if (rcas) {
        vka_barrier(g_cb);
        memset(pc, 0, 64); pc[0] = nf_bits(exp2f(-sharp));   // FsrRcasCon's con0.x (the packed half at word 1 is for the 16-bit path)
        pc[18] = (uint32_t)rc[4]; pc[19] = (uint32_t)rc[5];
        if (!nf_pass(p2, g_nf.mv, VK_IMAGE_LAYOUT_GENERAL, vb, lb, pc, ow, oh)) return 0;
    }
    vka_barrier(g_cb);
    static uint32_t lw, lh, lo, lk; if (a->w != lw || a->h != lh || b->w != lo || (uint32_t)(kernel << 2 | sq << 1 | rcas) != lk) {   // logged again at every size or mode change
        lw = a->w; lh = a->h; lo = b->w; lk = (uint32_t)(kernel << 2 | sq << 1 | rcas);
        VLOG("NDSR upscaler replaced by %s: %dx%d at %d,%d of %ux%u -> %ux%u at %d,%d of %ux%u, input %s, output %s (DM_VK_NDSR: 0 the game's network, 1 the stretch, 2 FSR 1, 3 nearest)",
             kernel == 1 ? "a bilinear sample" : kernel == 2 ? "the nearest texel" : rcas ? "FSR 1 (EASU + RCAS)" : "FSR 1 (EASU)", rc[2], rc[3], rc[0], rc[1], a->w, a->h, ow, oh, rc[4], rc[5], b->w, b->h,
             sq ? "sqrt(colour), squared at the end" : "linear", ns == NS_RGB10 ? "RGB10A2" : ns == NS_RGBA8 ? "RGBA8" : packed ? "packed words (R32_UINT view)" : "floats"); }
    return 1;
}
// agl's NDSR network by its interface (the upscaler networks of agl_ndsr.pck, agl_ndsr_vr.pck and agl_ndsr_vr_light.pck in every library seen: Donkey Kong Bananza 24,
// Ocarina of Time 52, Mario Kart World 30, Splatoon Raiders 20): HMMA lowered in the module, one combined 2D texture (the input), one written 2D storage image (the output), one
// read-only storage buffer (the weights) and the push bank (the rectangles); nothing else but the support buffer and driver segments. A purely spatial network: no history,
// motion or depth, so a spatial upscaler can take its place
// Whether a network that DM_VK_NDSR can replace has been dispatched in this run (its input and output fit, whatever the mode): the launcher's in-game panel shows its
// Upscaler rows only then (Native.ndsrStatus, nxlaunch.c). 0 = not yet
static _Atomic int g_ndsr_fits;
__attribute__((visibility("default"))) int nxhost_ndsr_status(void) { return atomic_load_explicit(&g_ndsr_fits, memory_order_relaxed); }
static int ndsr_iface(const vka_shader *s) {
    const dmsh_vk_entry *e = s->e;
    if (!e || !s->b || e->stage != DMSH_VK_STAGE_CS || !(e->flags & DMSH_VK_F_HMMA)) return 0;
    int nt = 0, ni = 0, ns = 0, nb = 0;
    for (unsigned i = 0; i < e->bind_count; i++) {
        const dmsh_vk_bind *x = &s->b[i];
        switch (x->kind) {
        case DMSH_VK_KIND_TEX: if (x->desc != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || !x->skind || x->dim != 1 || x->count > 1) return 0; nt++; break;
        case DMSH_VK_KIND_IMG: if (x->desc != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || !(x->flags & DMSH_VK_BF_RW) || (x->flags & DMSH_VK_BF_ATOMIC) || x->dim != 1 || x->count > 1) return 0; ni++; break;
        case DMSH_VK_KIND_SBUF: if (x->flags & DMSH_VK_BF_RW) return 0; ns++; break;
        case DMSH_VK_KIND_DRVCB: if (x->reg == DMSH_PUSH_BANK) nb++; break;
        case DMSH_VK_KIND_SUPPORT: break;
        default: return 0;
        }
    }
    return nt == 1 && ni == 1 && ns == 1 && nb == 1;
}
static int ndsr_known(const vka_shader *s) {
    const dmsh_vk_entry *ce = s->e;
    return s->key == 0x14a8aaf3e0a9edbdull || s->key == 0x9e5597e2fcfc3c2full || s->key == 0x7629d857a0a93833ull || s->key == 0x3b716012fcd10575ull
                  || (ce->local[0] == 128 && ce->local[1] == 1 && ce->local[2] == 1 && ce->shared >= 8000 && ce->shared <= 12000 && (ce->flags & 0x84) == 0x84);
}
int vka_ndsr_candidate(const vka_shader *s) { return ndsr_known(s) || ndsr_iface(s); }
// ---------- SGSR 1 in place of a game's neural upscaler (DM_VK_NDSR=4) ----------
// Qualcomm's Snapdragon Game Super Resolution 1 (vka_ndsr_sgsr.h, dm/gfx/vk_android/sgsr/ndsr_sgsr.comp, BSD-3-Clause): a 12-tap Lanczos-like scale with edge-adaptive
// sharpening in one compute pass, made for Adreno. The same contract as FSR's passes (ndsr_fsr): the layouts, sampler and pass of nf_ready / nf_pass, the stores of
// fsr/ndsr_out.h (B10G11R11 as floats where it has storage use, else packed words through an R32_UINT view), sq squares at the end. 0 = not done: the caller runs FSR 1
static struct { VkPipeline p[NS_COUNT][2][2]; signed char bad[NS_COUNT][2][2]; } g_sg;   // [store (ns_store)][sq][a0]
// a0: the RGBA8 store writes alpha 0 (specialization constant 2, NDSR headers of interface 3: fsr/ndsr_out.h NDSR_ALPHA_SPEC; vka_fgrules.h fgr_ui_alpha decides it)
static int ndsr_sgsr(int tin, int tout, vka_img *a, vka_img *b, VkFormat fb, int sq, const int rc[8], int a0) {   // fb: the output texture's format (vka_tex_id_vkfmt); rc: ndsr_rects
    int ns = ns_store(fb);
    if (!nf_ready() || ns < 0 || !(a->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) return 0;
    int packed = ns == NS_PACKED; a0 = a0 && ns == NS_RGBA8 && VKA_NDSR_SGSR_ABI >= 3;
    VkPipeline *pp = &g_sg.p[ns][sq][a0];
    if (!*pp && !g_sg.bad[ns][sq][a0]) {   // made at first use, by store, input encoding (specialization constant 0) and alpha (constant 2)
#ifdef __ANDROID__
        static const uint32_t *const code[NS_COUNT] = {vka_ndsr_sgsr, vka_ndsr_sgsr_packed, vka_ndsr_sgsr_rgba8, vka_ndsr_sgsr_rgb10};
        static const size_t size[NS_COUNT] = {sizeof vka_ndsr_sgsr, sizeof vka_ndsr_sgsr_packed, sizeof vka_ndsr_sgsr_rgba8, sizeof vka_ndsr_sgsr_rgb10};
#elif NDSR_RECTS
        static const uint32_t *const code[NS_COUNT] = {vka_ndsr_sgsr, vka_ndsr_sgsr_packed, vka_ndsr_sgsr_rgba8};
        static const size_t size[NS_COUNT] = {sizeof vka_ndsr_sgsr, sizeof vka_ndsr_sgsr_packed, sizeof vka_ndsr_sgsr_rgba8};
#else   // (no RGBA8 module: ns_store never picks it)
        static const uint32_t *const code[NS_COUNT] = {vka_ndsr_sgsr, vka_ndsr_sgsr_packed, NULL};
        static const size_t size[NS_COUNT] = {sizeof vka_ndsr_sgsr, sizeof vka_ndsr_sgsr_packed, 0};
#endif
        VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size[ns], .pCode = code[ns]};
        VkShaderModule m = VK_NULL_HANDLE; VkResult r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
        uint32_t sv[2] = {(uint32_t)sq, (uint32_t)a0}; VkSpecializationMapEntry se[2] = {{0, 0, 4}, {2, 4, 4}}; VkSpecializationInfo spi = {a0 ? 2u : 1u, se, a0 ? 8u : 4u, sv};   // (constant 2 only when set: the modules before interface 3 have none)
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                          .module = m, .pName = "main", .pSpecializationInfo = &spi}, .layout = g_nf.lay};
        if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, pp);
        if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
        if (r) { *pp = VK_NULL_HANDLE; g_sg.bad[ns][sq][a0] = 1; VRED("NDSR SGSR: pipeline (%s%s, input %s): %d: FSR 1 instead", ns == NS_RGB10 ? "RGB10A2" : ns == NS_RGBA8 ? "RGBA8" : packed ? "packed" : "floats", a0 ? ", alpha 0" : "", sq ? "sqrt" : "linear", r); }
    }
    if (!*pp) return 0;
    VkImageLayout la = VK_IMAGE_LAYOUT_GENERAL, lb = VK_IMAGE_LAYOUT_GENERAL;
    VkImageView va = vka_tex_id_view_rec(tin, g_cb, 1, 0, &la);   // dim 1: 2D; sampled
    VkImageView vb = packed ? vka_tex_id_view_bits(tout, g_cb, &lb) : vka_tex_id_view_rec(tout, g_cb, 1, 1, &lb);   // (a storage view: the image gains storage use if it had none)
    if (!va || !vb) { VRED_ONCE("NDSR SGSR: no %s view (texture IDs %d -> %d)", va ? "output" : "input", tin, tout); return 0; }
    float vp[4] = {1.0f / a->w, 1.0f / a->h, (float)a->w, (float)a->h};   // SGSR's ViewportInfo (the texture: its texel steps)
    uint32_t pc[NF_PC] = {0}; for (int i = 0; i < 4; i++) pc[i] = nf_bits(vp[i]);
    pc[4] = (uint32_t)rc[6]; pc[5] = (uint32_t)rc[7]; pc[6] = (uint32_t)rc[4]; pc[7] = (uint32_t)rc[5]; for (int i = 0; i < 4; i++) pc[8 + i] = nf_bits((float)rc[i]);
    vka_barrier(g_cb);
    if (!nf_pass(*pp, va, la, vb, lb, pc, (uint32_t)rc[6], (uint32_t)rc[7])) return 0;
    vka_barrier(g_cb);
    static uint32_t lw, lh, lo, lk; static int out_w, out_h;
    if (a->w != lw || a->h != lh || b->w != lo || out_w != rc[6] || out_h != rc[7] || (uint32_t)(a0 << 3 | sq << 2 | ns) != lk) {
        out_w = rc[6]; out_h = rc[7];
        lw = a->w; lh = a->h; lo = b->w; lk = (uint32_t)(a0 << 3 | sq << 2 | ns);
        VLOG("NDSR upscaler replaced by SGSR 1: %dx%d at %d,%d of %ux%u -> %dx%d at %d,%d of %ux%u, input %s, output %s (DM_VK_NDSR: 0 the game's network, 1 the stretch, 2 FSR 1, 3 nearest, 4 SGSR 1)",
             rc[2], rc[3], rc[0], rc[1], a->w, a->h, rc[6], rc[7], rc[4], rc[5], b->w, b->h, sq ? "sqrt(colour), squared at the end" : "linear",
             ns == NS_RGB10 ? "RGB10A2" : ns == NS_RGBA8 ? (a0 ? "RGBA8, alpha 0 (fg_ui_alpha: the HUD's coverage for frame generation's UI layer)" : "RGBA8") : packed ? "packed words (R32_UINT view)" : "floats"); }
    return 1;
}
// Publish the mapped rectangle only after the GPU command was recorded. A failed replacement
// must not move the HUD or the present if the original network runs.
static void ndsr_done(vka_img *im, VkImageLayout layout, const int rc[8], const vka_fit_map *map, int alpha) {
    vka_fit_written(&im->fit, vka_exec_frame(), rc + 4, map);
    vka_fgui_ndsr(g_cb, im, layout, rc + 4, NDSR_RECTS, alpha);
    g_dispatches++;
}
// ---------- Dispatch order ----------
// NVN orders a dispatch against the work after it only through the game's barriers (nvnCommandBufferBarrier: ORDER_PRIMITIVES, the invalidations), which the replay
// records as full barriers (vka_exec.c OP_BARRIER), or narrower between dispatches (vka_gbar.c). The replay used to record a full barrier after every dispatch as well: consecutive dispatches never overlapped, and
// each paid a barrier of its own on top of the game's. Pokémon Pokopia's dispatches grow over a session (11 a frame at the start, about 1,000 after an hour, with 1.8 full
// barriers each), and on an Adreno 750 with Turnip its GPU time a frame went from 5 ms to 22 ms with the draws the same (docs/reference/rendering.md "A full barrier after
// every dispatch"). So the barrier after a dispatch is left pending and recorded only before other GPU work in the same command buffer (draws, clears, copies, inline
// updates, counters, the submission's end: vka_disp_settle), which the host's own steps may have needed it for; a full barrier recorded meanwhile, the game's included,
// settles it. Kept at once: a dispatch whose shared memory is in the spill buffer (the next one reuses its slices), DM_VK_NANSCAN, DM_VK_DISPATCH_ORDER=1 (live: the barrier after every dispatch, as before)
_Atomic(VkCommandBuffer) vka_disp_pend;
static uint64_t g_disp_settled, g_disp_saved;   // pending barriers recorded later / never needed (the next dispatch, or another barrier, came first): the census line
uint64_t vka_disp_cleared;   // pending barriers a full barrier settled (vka_barrier_at), vka_disp_settle's own included
void vka_disp_settle(VkCommandBuffer cb) {
    if (!cb || atomic_load_explicit(&vka_disp_pend, memory_order_relaxed) != cb) return;
    g_disp_settled++;
    vka_barrier_stages(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);   // (clears vka_disp_pend)
}
// The census: dispatches by shader key and the game's call site (p_dispatch.caller, a module offset), so a log says whose work a frame's dispatches are
int vka_mod_off(uint64_t addr, const char **name, uint64_t *off);   // vka_mem.c
enum { DC_N = 256 };
static struct { uint64_t key, caller, n, groups; } g_dc[DC_N]; static uint64_t g_dc_drop, g_dc_frame;
static void disp_count(uint64_t key, uint64_t caller, uint64_t groups) {
    uint64_t h = (key ^ caller * 0x9e3779b97f4a7c15ull) * 0xff51afd7ed558ccdull;
    for (int k = 0; k < DC_N; k++) {
        int i = (int)((h >> 56) + (uint64_t)k) % DC_N;
        if (!g_dc[i].n) { g_dc[i].key = key; g_dc[i].caller = caller; }
        else if (g_dc[i].key != key || g_dc[i].caller != caller) continue;
        g_dc[i].n++; g_dc[i].groups += groups; return;
    }
    g_dc_drop++;
}
void vka_disp_census(uint64_t frame) {
    uint64_t nf = frame > g_dc_frame ? frame - g_dc_frame : 0, all = g_dc_drop; int idx[6], n = 0;
    for (int i = 0; i < DC_N; i++) {
        if (!g_dc[i].n) continue;
        all += g_dc[i].n;
        int j;
        if (n < 6) idx[j = n++] = i; else if (g_dc[i].n > g_dc[idx[5]].n) idx[j = 5] = i; else continue;
        while (j > 0 && g_dc[idx[j - 1]].n < g_dc[idx[j]].n) { int t = idx[j - 1]; idx[j - 1] = idx[j]; idx[j] = t; j--; }
    }
    if (nf && all) {
        char b[900]; size_t o = (size_t)snprintf(b, sizeof b, "dispatches up to frame %llu: %.1f a frame; barriers after them recorded %.1f a frame, not needed %.1f (DM_VK_DISPATCH_ORDER); most:",
                                                 (unsigned long long)frame, all / (double)nf, g_disp_settled / (double)nf,
                                                 (g_disp_saved + (vka_disp_cleared > g_disp_settled ? vka_disp_cleared - g_disp_settled : 0)) / (double)nf);
        for (int k = 0; k < n && o < sizeof b; k++) {
            uint64_t c = g_dc[idx[k]].caller, off = c; const char *mn = "?"; vka_mod_off(c, &mn, &off);
            o += (size_t)snprintf(b + o, sizeof b - o, "%s %016llx from %s+%#llx %.1f a frame (%.0f groups each)", k ? "," : "", (unsigned long long)g_dc[idx[k]].key,
                                  mn, (unsigned long long)off, g_dc[idx[k]].n / (double)nf, g_dc[idx[k]].groups / (double)g_dc[idx[k]].n);
        }
        VLOG("%s", b);
    }
    memset(g_dc, 0, sizeof g_dc); g_dc_drop = 0; g_dc_frame = frame; g_disp_settled = g_disp_saved = vka_disp_cleared = 0;
}
// ---------- Dispatch objects (DM_VK_DISP_OBJ, diagnostic) ----------
// Pokémon Pokopia's compute dispatches grow over a session (dm/games/0400A3A01EE4C000/README.md "Android"): one small chain a frame for every object of its effect system,
// and the number of objects grows. Whether the game keeps objects it should have retired (waiting for something the host answers) or simply has more of them shows in their
// lives: DM_VK_DISP_OBJ=<hex key>[,…] (or 1: every compute shader; restart) takes each dispatch of those shaders as one object's, known by the guest addresses of the
// storage buffers it binds (and, as a second reading, of storage and uniform buffers: a uniform buffer from a ring changes every frame, one of the object's own does not),
// and every DM_VK_DISP_OBJ_EVERY frames (default 600, live) logs per shader (`dispatch objects`) how many objects ran, how many appeared and how many stopped running since
// the last line, their ages, and what the first 8 words of the object's first storage buffer held when its last dispatch was recorded (the CPU's view, which is what the
// GPU left there by then): how many changed since the last line and how many are all zeros, and the oldest object's words. A second line (`dispatch objects: SyncWait`)
// counts the game's nvnSyncWait answers and nvnQueueFinish calls in the same frames (hle_nvn.c nvn_sync_wait_n)
enum { DO_N = 1 << 16, DO_K = 256 };
typedef struct { uint64_t key, id, a0, first, last, nd, nd0; uint32_t w[8], wc[8]; uint8_t used, kind, seen; } dobj;
static dobj *g_do; static uint64_t g_do_keys[64], g_do_frame, g_do_full; static int g_do_nk = -1, g_do_all;
__attribute__((weak)) _Atomic uint64_t nvn_sync_wait_n[5];
uint64_t vka_frame(void);
static int dobj_on(uint64_t key) {
    if (g_do_nk < 0) {
        g_do_nk = 0; const char *q = getenv("DM_VK_DISP_OBJ");
        if (q && !strcmp(q, "1")) g_do_all = 1;
        else for (; q && *q && g_do_nk < 64;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; g_do_keys[g_do_nk++] = k; q = *e == ',' ? e + 1 : e; }
        if ((g_do_all || g_do_nk) && !(g_do = calloc(DO_N, sizeof *g_do))) { g_do_all = 0; g_do_nk = 0; }
        if (g_do) VLOG("dispatch objects (DM_VK_DISP_OBJ): %s, a line every DM_VK_DISP_OBJ_EVERY frames", g_do_all ? "every compute shader" : "the shaders listed");
    }
    if (!g_do) return 0;
    if (g_do_all) return 1;
    for (int i = 0; i < g_do_nk; i++) if (g_do_keys[i] == key) return 1;
    return 0;
}
static uint64_t do_mix(uint64_t h, uint64_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); return h * 0xff51afd7ed558ccdull; }
static dobj *dobj_slot(dobj *t, uint64_t key, uint64_t id, int kind) {
    uint64_t h = do_mix(do_mix(key, id), (uint64_t)kind);
    for (int k = 0; k < 256; k++) { dobj *o = &t[(h + (uint64_t)k) & (DO_N - 1)]; if (!o->used || (o->key == key && o->id == id && o->kind == kind)) return o; }
    return NULL;
}
static void dobj_note(uint64_t key, const vka_res *r, int n) {
    if (!dobj_on(key)) return;
    uint64_t hs = 1, hu = 1, a0 = 0, f = vka_frame(); int b0 = 1 << 30;
    for (int i = 0; i < n; i++) {
        if (r[i].what != VKA_R_BUF) continue;
        if (r[i].desc == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) { hs = do_mix(do_mix(hs, r[i].addr), r[i].size); if (r[i].binding < b0) { b0 = r[i].binding; a0 = r[i].addr; } }
        else hu = do_mix(hu, r[i].addr);
    }
    for (int kind = 0; kind < 2; kind++) {
        uint64_t id = kind ? do_mix(hs, hu) : hs;
        dobj *o = dobj_slot(g_do, key, id, kind);
        if (!o) { g_do_full++; continue; }
        if (!o->used) { memset(o, 0, sizeof *o); o->used = 1; o->key = key; o->id = id; o->kind = (uint8_t)kind; o->a0 = a0; o->first = f; }
        o->last = f; o->nd++;
        if (!kind && a0 && !cpu_read(a0, o->w, sizeof o->w)) memset(o->w, 0, sizeof o->w);
    }
}
void vka_dobj_census(uint64_t frame) {
    if (!g_do || frame < g_do_frame + (uint64_t)VKA_ENV("DM_VK_DISP_OBJ_EVERY", 600)) return;
    uint64_t ws = g_do_frame, nf = frame - ws;
    static struct { uint64_t key, nd, live[2], born[2], gone[2], age[3], chg, zero; const dobj *old; } k[DO_K]; int nk = 0;
    memset(k, 0, sizeof k);
    for (int i = 0; i < DO_N; i++) {
        dobj *o = &g_do[i]; if (!o->used) continue;
        int j = 0; while (j < nk && k[j].key != o->key) j++;
        if (j == nk) { if (nk == DO_K) continue; k[nk++].key = o->key; }
        int kd = o->kind;
        if (o->last <= ws) { k[j].gone[kd]++; continue; }   // ran in the window before, not in this one
        k[j].live[kd]++; k[j].born[kd] += o->first > ws;
        if (kd) continue;
        k[j].nd += o->nd - o->nd0;
        uint64_t age = frame - o->first; k[j].age[age < 3600 ? 0 : age < 36000 ? 1 : 2]++;
        if (o->seen && memcmp(o->w, o->wc, sizeof o->w)) k[j].chg++;
        int z = 1; for (int w = 0; w < 8; w++) z &= o->w[w] == 0; k[j].zero += z;
        if (!k[j].old || o->first < k[j].old->first) k[j].old = o;
    }
    for (int a = 0; a < 6 && a < nk; a++) {   // the 6 shaders with the most dispatches in the window
        int m = a; for (int b = a + 1; b < nk; b++) if (k[b].nd > k[m].nd) m = b;
        if (m != a) { __typeof__(k[0]) t = k[a]; k[a] = k[m]; k[m] = t; }
        if (!k[a].nd) break;
        const dobj *o = k[a].old;
        VLOG("dispatch objects of %016llx, frames %llu-%llu: %.1f dispatches a frame; by storage buffers %llu objects ran (%llu new, %llu stopped since the last line; %llu under 3,600 frames old, "
             "%llu up to 36,000, %llu older; first words changed since the last line in %llu, all zero in %llu); by storage and uniform buffers %llu ran (%llu new, %llu stopped); "
             "oldest: storage %#llx from frame %llu, %llu dispatches, words %08x %08x %08x %08x %08x %08x %08x %08x",
             (unsigned long long)k[a].key, (unsigned long long)ws, (unsigned long long)frame, k[a].nd / (double)nf, (unsigned long long)k[a].live[0], (unsigned long long)k[a].born[0],
             (unsigned long long)k[a].gone[0], (unsigned long long)k[a].age[0], (unsigned long long)k[a].age[1], (unsigned long long)k[a].age[2], (unsigned long long)k[a].chg,
             (unsigned long long)k[a].zero, (unsigned long long)k[a].live[1], (unsigned long long)k[a].born[1], (unsigned long long)k[a].gone[1],
             (unsigned long long)(o ? o->a0 : 0), (unsigned long long)(o ? o->first : 0), (unsigned long long)(o ? o->nd : 0),
             o ? o->w[0] : 0, o ? o->w[1] : 0, o ? o->w[2] : 0, o ? o->w[3] : 0, o ? o->w[4] : 0, o ? o->w[5] : 0, o ? o->w[6] : 0, o ? o->w[7] : 0);
    }
    static uint64_t s0[5]; uint64_t s[5]; for (int i = 0; i < 5; i++) s[i] = atomic_load_explicit(&nvn_sync_wait_n[i], memory_order_relaxed);
    VLOG("dispatch objects: SyncWait in frames %llu-%llu: %llu already signaled, %llu satisfied after a wait, %llu timed out on a fenced sync, %llu on a sync never fenced; "
         "QueueFinish %llu; %llu objects not kept (table full)", (unsigned long long)ws, (unsigned long long)frame, (unsigned long long)(s[0] - s0[0]), (unsigned long long)(s[1] - s0[1]),
         (unsigned long long)(s[2] - s0[2]), (unsigned long long)(s[3] - s0[3]), (unsigned long long)(s[4] - s0[4]), (unsigned long long)g_do_full);
    memcpy(s0, s, sizeof s0); g_do_full = 0;
    // Objects that did not run in this window are dropped; the rest move into a fresh table (open addressing keeps no holes), their words kept as this line's
    dobj *t = calloc(DO_N, sizeof *t);
    if (!t) { memset(g_do, 0, (size_t)DO_N * sizeof *g_do); g_do_frame = frame; return; }
    for (int i = 0; i < DO_N; i++) {
        dobj *o = &g_do[i]; if (!o->used || o->last <= ws) continue;
        dobj *p = dobj_slot(t, o->key, o->id, o->kind); if (!p) continue;
        *p = *o; p->seen = 1; p->nd0 = o->nd; memcpy(p->wc, o->w, sizeof p->wc);
    }
    free(g_do); g_do = t; g_do_frame = frame;
}
// 1 when the loader wrote a window_table row's DLSS lever (loader.c dm_window_lever): the game's DLSS output is then not the size its NDSR network was made for, so
// DM_VK_NDSR=0 takes SGSR 1 instead and a network that cannot be replaced says so (once each); none where the loader is not linked
__attribute__((weak)) int dm_window_lever(void) { return 0; }
// The docked spatial-ratio index the loader wrote (loader.c dm_docked_sr_idx, DM_DOCKED_SR_IDX), -1 none: the game then runs the NDSR network of that index, which the
// replacement must take (else one line), and a run with no NDSR network dispatched at all says so once (a missing network leaves the scene black)
__attribute__((weak)) int dm_docked_sr_idx(void) { return -1; }
static _Atomic int g_ndsr_seen;   // an NDSR network reached the replacement block in this run
static void dsr_watch(void) {
    static _Atomic int said; static uint64_t first;
    if (atomic_load_explicit(&said, memory_order_relaxed) || atomic_load_explicit(&g_ndsr_seen, memory_order_relaxed) || dm_docked_sr_idx() < 0) return;
    uint64_t vka_frame(void); uint64_t f = vka_frame();
    if (!first) { first = f ? f : 1; return; }
    if (f >= first + 1800 && !atomic_exchange(&said, 1))
        VRED("NDSR: docked SR idx %d is written and no NDSR network was dispatched in %llu frames: its network may be missing from the shader library (a black scene; "
             "\"compute shader ... missing\" lines), or the game takes another path", dm_docked_sr_idx(), (unsigned long long)(f - first));
}
typedef struct {
    VkBuffer buf;
    VkDeviceSize off;
    uint32_t value;
} first_store_write;

static unsigned first_store_prepare(const vka_dstate *d, const p_dispatch *dp, const vka_shader *cs,
                                    first_store_write writes[DMSH_VK_FIRST_STORE_MAX], c0_at *c0) {
    unsigned count = cs->e->first_store_count;
    if (!count || dp->ind || dp->x <= 0 || dp->y <= 0 || dp->z <= 0) return 0;
    // The one-dimensional guard proves CTA.x and lane.x only.
    const uint16_t *local = cs->e->local;
    if (local[1] == 1 && local[2] == 1 && (dp->y != 1 || dp->z != 1)) return 0;
    if ((uint64_t)dp->x * local[0] > UINT32_MAX || (uint64_t)dp->y * local[1] > UINT32_MAX ||
        (uint64_t)dp->z * local[2] > UINT32_MAX) return 0;

    const uint8_t *records = vka_shlib_first_stores(cs->lib, cs->e);
    for (unsigned i = 0; i < count; i++) {
        dmsh_vk_first_store store;
        memcpy(&store, records + i * DMSH_VK_FIRST_STORE_SIZE, sizeof store);
        vka_range range = d->b.ssbo[5][store.reg];
        VkDeviceSize offset = (VkDeviceSize)store.word * 4;
        uint64_t align = cs->lib->h->ssbo_align;
        uint64_t bias = align ? range.addr & (align - 1) : 0;
        VkDescriptorBufferInfo dest;
        if (!range.addr || (range.addr & 3) || offset + 4 > range.size || range.size > UINT64_MAX - bias ||
            !ssbo_desc(range.addr - bias, range.size + bias, &dest) ||
            bias + offset + 4 > dest.range || (dest.offset & 3))
            return 0;
        writes[i] = (first_store_write){dest.buffer, dest.offset + bias + offset, store.value};
    }

    vka_span support;
    if (!vka_scratch(VKA_SUPPORT_SIZE, V.ub_align, &support)) return 0;
    float already_written = 1.0f;
    memcpy(support.ptr, g_support.ptr, VKA_SUPPORT_SIZE);
    memcpy(support.ptr, &already_written, sizeof already_written);
    c0->first_store_support = support;
    return count;
}

static void first_store_record(const first_store_write *writes, unsigned count) {
    if (!count) return;
    vka_barrier_stages(g_cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    for (unsigned i = 0; i < count; i++) {
        if (i) vka_barrier_stages(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        vk.vkCmdUpdateBuffer(g_cb, writes[i].buf, writes[i].off, sizeof writes[i].value, &writes[i].value);
    }
    vka_barrier_stages(g_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
}

// Disabled dispatch diagnostics used to scan the environment twice per dispatch.
// Only cache the parsed range and key-list presence. An active list keeps its
// original unbounded length, and no getenv pointer survives a live change.
static int dispatch_skip(unsigned long long di, vka_shader *const *sh) {
    static uint32_t gen;
    static unsigned long long lo, hi;
    static int range, keys;
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_acquire);
    if (g_replay_variant == VKAP_BASELINE || gen != g) {
        const char *sk = VKA_ENV_STR("DM_VK_DISPATCH_SKIP");
        range = sk && *sk;
        if (range) {
            char *e;
            lo = strtoull(sk, &e, 10);
            hi = *e == ',' ? strtoull(e + 1, NULL, 10) : ~0ull;
        }
        const char *s = VKA_ENV_STR("DM_VK_DISPATCH_SKIP_KEY");
        keys = s && *s;
        gen = g;
    }
    if (range && di >= lo && di <= hi) return 1;
    uint64_t key = sh[5]->key;
    if (VKA_ENV("DM_VK_SKIP_NDVE", 1) && vka_is_ndve_key(key)) return 1;
    if (bisect_drop(sh) || vka_cap_dry()) return 1;
    if (keys) for (const char *p = VKA_ENV_STR("DM_VK_DISPATCH_SKIP_KEY"); p && *p;) {
        char *e; unsigned long long k = strtoull(p, &e, 16);
        if (e == p) break;
        if (k == key) return 1;
        p = *e == ',' ? e + 1 : e;
    }
    return 0;
}

void vka_dispatch(vka_dstate *d, const p_dispatch *dp) {
    if (!g_cb || !draws_on() || !statics()) { g_skipped++; return; }
    if (!d->inited) vka_dstate_reset(d);
    vka_rp_end();
    dsr_watch();   // (DM_DOCKED_SR_IDX only: a few loads and a return otherwise)
    vka_shader *sh[VKA_NSTAGE] = {0}; unsigned bad = 0;
    if (!resolve(vka_bound_program(d, 5), 5, &sh[5], &bad)) SKIP("dispatch skipped: no shader library");
    if (bad) { g_skipped++; SKIP_COUNT(bad); return; }   // (a missing compute shader: logged once per key by vka_shader.c miss_compute; resolved again when the layer grows)
    if (!sh[5]) SKIP("dispatch with no compute shader bound: skipped");
    if (dp->ind && sh[5]->empty_compute) {
        static _Atomic int logged;
        if (!atomic_exchange(&logged, 1)) VLOG("indirect dispatch of empty compute shader %016llx elided", (unsigned long long)sh[5]->key);
        vka_barrier(g_cb);
        g_dispatches++;
        return;
    }
    if (VKA_ENV("DM_VK_SKIP_NDVE", 1) && vka_is_ndve_key(sh[5]->key)) {
        if (vka_nan_on()) vka_tex_watch_dispatch(sh[5]->key);
        vka_barrier(g_cb);
        g_dispatches++;
        return;
    }
    // As for draws, layouts live for the device. Compute uses only stage 5.
    // Keep resolving the pipeline (including image retyping) and resources every time.
    static vka_shader *last_cs;
    static vka_layout last_layout;
    vka_layout lay;
    int hit = g_replay_variant != VKAP_BASELINE && last_cs == sh[5];
    if (g_cost) { g_cost->cs_lookups++; g_cost->cs_hits += hit; }
    if (hit) lay = last_layout;
    else {
        if (!vka_layout_of(sh, 1, &lay)) SKIP("dispatch skipped: no pipeline layout");
        if (g_replay_variant != VKAP_BASELINE) { last_cs = sh[5]; last_layout = lay; }
    }
    if (vka_nan_on()) vka_tex_watch_dispatch(sh[5]->key);
    d->b.dispatch[0] = (uint32_t)dp->x; d->b.dispatch[1] = (uint32_t)dp->y; d->b.dispatch[2] = (uint32_t)dp->z; d->b.nvn2 = (uint32_t)vka_nvn2();
    VkBuffer ib = VK_NULL_HANDLE; VkDeviceSize io = 0;
    if (dp->ind && (!addr_need(dp->ind, 12, &ib, &io, "indirect dispatch arguments") || (io & 3))) SKIPD(VKS_GUESTMEM, "indirect dispatch arguments at %#llx are not in placed guest RAM: skipped", (unsigned long long)dp->ind);
    uint32_t sb = spill_bytes(sh[5]); uint64_t ns = 0;   // shared memory in the spill buffer: the slices this dispatch binds (spill_buf)
    if (sb) {
        if (!spill_buf(sb)) SKIP("dispatch of %016llx skipped: no shared memory spill buffer of %u bytes", (unsigned long long)sh[5]->key, sb);
        uint64_t cap = g_spill_cap / sb, total = dp->ind ? cap : (uint64_t)(dp->x > 0 ? dp->x : 0) * (uint64_t)(dp->y > 0 ? dp->y : 0) * (uint64_t)(dp->z > 0 ? dp->z : 0);
        ns = total < cap ? total : cap; if (!ns) ns = 1;
        g_spill_range = ns * sb;
        if (dp->ind) VRED_ONCE("indirect dispatch of a program with its shared memory in the spill buffer (%016llx): its %llu slices are shared by workgroups that many apart", (unsigned long long)sh[5]->key, (unsigned long long)ns);
    }
    c0_at c0 = {0};
    walk_all(d, sh);
    VkPipeline p;
    uint64_t pipe_begin;
    if (g_do_nk || g_do_all) dobj_note(sh[5]->key, g_wk.r[5], g_wk.n[5]);   // DM_VK_DISP_OBJ (g_do_nk -1: not read yet)
    ind_note_dispatch(sh[5]->key, g_wk.r[5], g_wk.n[5]);   // DM_VK_IND_PEEK=4: who may write indirect arguments
    {   // DM_VK_BIND_LOG=<hex key>[,…]: the binding records of those compute shaders' dispatches (the first 12 in all) (what each binding is bound to), to follow a pass's inputs and outputs
        static _Atomic int nb; int hit = bind_log_hit(sh[5]->key, 0);
        trace_bindings(sh, 1, hit);
        if (hit > 0 && atomic_fetch_add(&nb, 1) < 12)
            for (int i = 0; i < g_wk.n[5]; i++) { const vka_res *x = &g_wk.r[5][i]; char why[320] = "";
                if ((x->what == VKA_R_TEX || x->what == VKA_R_IMG) && x->tid) vka_tex_id_desc(x->tid, why, sizeof why);
                VLOG("bindings of %016llx: binding %u elem %u what %u desc %u dim %#x flags %#x tid %d sid %d addr %#llx size %#llx %s", (unsigned long long)sh[5]->key, x->binding, x->elem, x->what, x->desc,
                     x->dim, x->flags, x->tid, x->sid, (unsigned long long)x->addr, (unsigned long long)x->size, why); }
    }
    // A game's NDSR upscaler (agl's neural super resolution: the scene's colour to the upscaler's target): its tensor (HMMA) arithmetic has no Adreno equivalent and runs
    // emulated, 5-7.6 ms of the GPU a frame on an Adreno 840 with Qualcomm's driver and 29-36 with Turnip v32 (Ocarina of Time), more the larger its output. DM_VK_NDSR
    // (live; the launcher's Upscaler setting) picks what runs instead: 0 = the game's network, 1 = a linear stretch of its input onto its output, 2 = FSR 1,
    // 3 = the nearest texel, 4 = Qualcomm's SGSR 1 (ndsr_sgsr, the default). Anything that does not fit runs the network.
    // A live mode change takes effect on the next dispatch. Build the network pipeline
    // only when the replacement declines or the player selects the original network.
    // fmt_ok is the device's answer for the formats, the same in every mode. Each change is logged once ("NDSR upscaler: DM_VK_NDSR=..."), and a network that a choice can
    // replace is reported to the launcher (nxhost_ndsr_status), which shows the panel's Upscaler rows only then
    { static int fmt_ok = -1, noted, last = -1; int mode = VKA_ENV("DM_VK_NDSR", 4), on = mode > 0;
      // Every variant of Donkey Kong Bananza's network: the exact 2x one (14a8aaf3e0a9edbd) and the others the game picks at other ratios (9e5597e2fcfc3c2f at 1.833: 27 ms of
      // the GPU at 1080p, a hitch at every step of the dynamic resolution, 2026-11-05), known by their shape: 128-wide workgroups in x, 8-12 KB of shared memory, flags 0x84
      // (seen: 14a8aaf3e0a9edbd 2x, 9e5597e2fcfc3c2f, a9fed0568668bf97, 7629d857a0a93833 at 67 %, 3b716012fcd10575 at 60 %: 9.6-10.9 KB of shared memory)
      int known = ndsr_known(sh[5]);
      // Other games' networks (Ocarina of Time's agl_ndsr_vr_light: fa3033d05c0a41d6, 7c511cc23ff85d14, 5.6 and 5.0 KB of shared memory) by their interface (ndsr_iface), when
      // their input says what it holds: B10G11R11, the colour (agl_ndsr.pck); E5B9G9R9, sqrt(colour) (agl_ndsr_vr_light: its pre-pass a335c1db6270c355 packs sqrt into
      // RGB9E5, and its network writes the colour). Another input (Splatoon Raiders' encoded colour) or output format: the network runs. DM_VK_NDSR_INPUT (live) = linear | sqrt
      // overrides what the input is taken to hold, for every network replaced
      int net = known || ndsr_iface(sh[5]);
      if (net && mode != last) {   // a change of choice: logged once, the blit's line again
        static const char *const name[] = {"the game's network", "a bilinear stretch", "FSR 1", "the nearest texel", "SGSR 1"};
        VLOG("NDSR upscaler: DM_VK_NDSR=%d (%s) from network %016llx's next dispatch on%s", mode, mode >= 0 && mode <= 4 ? name[mode] : "the game's network (unknown value)",
             (unsigned long long)sh[5]->key, last < 0 ? "" : " (a live change)");
        last = mode; noted = 0;
      }
      if (net) {
        int tin = 0, tout = 0;
        for (int i = 0; i < g_wk.n[5]; i++) { const vka_res *r = &g_wk.r[5][i];
          if (r->desc == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && r->tid) tin = r->tid; else if (r->desc == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && r->tid) tout = r->tid; }
        vka_img *a = tin ? vka_tex_id_img(tin, g_cb) : NULL, *b = tout ? vka_tex_id_img(tout, g_cb) : NULL;
        // The textures' own formats, not their images': an image is shared by the textures of one memory and shape and made in the first one's format (Ocarina of Time's
        // RGB9E5 input lives in a B10G11R11 image, so judged by the image it read as the colour: washed out, over-bright)
        VkFormat fa = tin ? vka_tex_id_vkfmt(tin) : VK_FORMAT_UNDEFINED, fb = tout ? vka_tex_id_vkfmt(tout) : VK_FORMAT_UNDEFINED;
        int sq = -1; char iv[16];
        if (a) sq = fa == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || known ? 0 : fa == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 ? 1 : -1;
        // Storage format alone does not distinguish encoded and linear inputs.
        int rgb10 = 0;
#ifdef __ANDROID__
#ifdef DM_WIDTH_NDSR_INPUT
        static const uint64_t all_inputs[][DM_WIDTH_NDSR_INPUT][2] = DM_GAME_NDSR_INPUT;
        const uint64_t (*inputs)[2] = all_inputs[DM_INDEX_NDSR_INPUT];
#else
        static const uint64_t inputs[][2] = DM_GAME_NDSR_INPUT;
#endif
        for (int i = 0; i < DM_GAME_NNDSR_INPUT; i++) if (inputs[i][0] == sh[5]->key) {
            rgb10 = inputs[i][1] == 1 && fa == VK_FORMAT_A2B10G10R10_UNORM_PACK32 && fb == fa && ns_store(fb) == NS_RGB10;
            int linear = inputs[i][1] == 2 && (fa == VK_FORMAT_R16G16B16A16_SFLOAT || fa == VK_FORMAT_R8G8B8A8_UNORM)
                         && fb == VK_FORMAT_R8G8B8A8_UNORM;
            sq = rgb10 ? 1 : linear ? 0 : -1;
            break;
        }
#endif
        if (vka_env_str("DM_VK_NDSR_INPUT", iv, sizeof iv) > 0 && iv[0]) sq = !strcmp(iv, "sqrt") ? 1 : !strcmp(iv, "linear") ? 0 : sq;
        int fits = a && b && sq >= 0 && a->aspect == VK_IMAGE_ASPECT_COLOR_BIT && b->aspect == VK_IMAGE_ASPECT_COLOR_BIT && a->samples <= 1 && b->samples <= 1
                   && (rgb10 || known || fb == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || (NDSR_RECTS && fb == VK_FORMAT_R8G8B8A8_UNORM));   // (RGBA8: Xenoblade Chronicles X: Definitive Edition's network writes its window texture)
        if (NDSR_ABI_MIXED && fits) { fits = 0; VRED_ONCE("NDSR stand-ins off: vka_ndsr_fsr.h is of interface %d and vka_ndsr_sgsr.h of %d (dm/gfx/vk_android/ndsr_spv.py regenerates both): the network runs",
                                                         VKA_NDSR_FSR_ABI, VKA_NDSR_SGSR_ABI); }
        int rc[8] = {0}; if (fits) ndsr_rects(d, a, b, rc);
        // If the grid cannot fill even the selected rectangle, only use a smaller, verified NVN2 region.
        const dmsh_vk_entry *ce = sh[5]->e;
        if (fits && !dp->ind && vka_ndsr_partial(sh[5]->ndsr_writes, ce->local, dp->x, dp->y, dp->z, rc[6], rc[7])) {
          uint32_t ow = b->w, oh = b->h;
          if (NDSR_RECTS || !d->b.nvn2 || !vka_ndsr_region(d->b.push[1], sh[5]->ndsr_writes, ce->local, dp->x, dp->y, dp->z, a->w, a->h, &ow, &oh))
            goto ndsr_net;
          rc[6] = (int)ow; rc[7] = (int)oh;
        }
        if (fits) atomic_store_explicit(&g_ndsr_fits, 1, memory_order_relaxed);
        if (dm_window_lever()) {   // the window table's DLSS lever (loader.c): the network was made for the game's own ratio
          if (!on && fits) { mode = 4; on = 1; { static _Atomic int lv_; if (!atomic_exchange(&lv_, 1)) VLOG("NDSR upscaler: DM_VK_NDSR=0 asks for the game's network, but the window table's DLSS lever changed its input size: SGSR 1 instead"); } }
          else if (!fits) VRED_ONCE("NDSR network %016llx cannot be replaced (input format %d, output format %d) and runs at the window table's sizes, not the ones it was made for", (unsigned long long)sh[5]->key, fa, fb);
        }
        atomic_store_explicit(&g_ndsr_seen, 1, memory_order_relaxed);
        if (dm_docked_sr_idx() >= 0 && on && !fits) {   // the docked index patch (loader.c): the game's network for that index runs emulated instead (slow), once per key
          static uint64_t dseen[16]; int k = 0; for (; k < 16 && dseen[k] && dseen[k] != sh[5]->key; k++) {}
          if (k < 16 && !dseen[k]) { dseen[k] = sh[5]->key; VRED("NDSR network %016llx (docked SR idx %d) cannot be replaced (input %s, format %d, output format %d, known %d): the game's network runs", (unsigned long long)sh[5]->key,
                                                                 dm_docked_sr_idx(), a ? "present" : "none", fa, fb, known); }
        }
        if (!on) goto ndsr_net;   // DM_VK_NDSR=0: the network itself
        if (a && b && !fits) { static uint64_t seen[16]; int k = 0; for (; k < 16 && seen[k] && seen[k] != sh[5]->key; k++) {}
          if (k < 16 && !seen[k]) { seen[k] = sh[5]->key; VLOG("NDSR network %016llx not replaced (DM_VK_NDSR): input format %d, output format %d: the network runs", (unsigned long long)sh[5]->key, fa, fb); } }
        static VkFormat src_fmt, dst_fmt;
        if (fits && a && b && (fmt_ok < 0 || src_fmt != a->f.vk || dst_fmt != b->f.vk)) {
          src_fmt = a->f.vk; dst_fmt = b->f.vk;
          VkFormatProperties fa, fb; vk.vkGetPhysicalDeviceFormatProperties(V.pd, a->f.vk, &fa); vk.vkGetPhysicalDeviceFormatProperties(V.pd, b->f.vk, &fb);
          fmt_ok = (fa.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) && (fa.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)
                && (fb.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT);
          if (!fmt_ok) VRED("NDSR blit: format %d -> %d cannot be blitted with a linear filter on this device: FSR or the network (DM_VK_NDSR)", a->f.vk, b->f.vk);
        }
        // Validate the network against its guest rectangles first. All replacement paths
        // below share the same physical output. The input and the native fallback are untouched.
        vka_fit_map map = {0};
        int full_out = fits && !rc[4] && !rc[5] && (uint32_t)rc[6] == b->w && (uint32_t)rc[7] == b->h;
        if (fits && NDSR_RECTS && a != b && vka_present_ndsr_fit(b, rc + 4, &map)) {
            rc[6] = map.dw; rc[7] = map.dh;
        }
        // A promoted reconstruction belongs to this exact full-image pair. Consume it before the generic RGBA8 SGSR pass.
        if (fits && mode == 4 && !sq && fa == VK_FORMAT_R8G8B8A8_UNORM && fb == fa && a->f.vk == fa && b->f.vk == fb &&
            (VKA_ENV("DM_VK_GSR2_OUTPUT", 0) || VKA_ENV("DM_VK_FSR4_SGSR", 0)) &&
            full_out && !rc[0] && !rc[1] && (uint32_t)rc[2] == a->w && (uint32_t)rc[3] == a->h && (b->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
          VkImageLayout la = VK_IMAGE_LAYOUT_GENERAL, lb = VK_IMAGE_LAYOUT_GENERAL;
          VkImageView va = vka_tex_id_view_rec(tin, g_cb, 1, 0, &la), vb = vka_tex_id_view_rec(tout, g_cb, 1, 1, &lb);
          if (la == VK_IMAGE_LAYOUT_GENERAL && lb == VK_IMAGE_LAYOUT_GENERAL && va && vb) {
            vka_barrier(g_cb);
            if (vka_gsr2_output(g_cb, a, b, va, vb, rc[6], rc[7]) || vka_fsr4_sgsr(g_cb, a, b, va, vb, rc[6], rc[7])) {
                ndsr_done(b, VK_IMAGE_LAYOUT_GENERAL, rc, &map, 0);
                return;
            }
          }
        }
        // Each stand-in that ran tells frame generation's UI layer (vka_fgui.c, fg_ui_src ndsr: nothing without it) the window rectangle it wrote, the picture without UI
        // fg_ui_alpha 1: SGSR writes the window's alpha 0, decided once here for the frame's snapshot (fgr_ui_alpha: the key, interface 3, the RGBA8 store, the route, frame generation on and available, the UI layer pass)
        int ui_a = 0, ui_r = fits && mode == 4 && vka_fgui_ndsr_route(&ui_a), a0 = ui_r && fgr_ui_alpha(ui_a, VKA_NDSR_SGSR_ABI, ns_store(fb) == NS_RGBA8, ui_r, vka_fg_on(), vka_fgui_ndsr_pass());
        if (fits && mode == 4 && ndsr_sgsr(tin, tout, a, b, fb, sq, rc, a0)) { ndsr_done(b, VK_IMAGE_LAYOUT_GENERAL, rc, &map, a0); return; }
        if (fits && mode == 4 && ndsr_fsr(tin, tout, a, b, fb, sq, 0, rc)) { ndsr_done(b, VK_IMAGE_LAYOUT_GENERAL, rc, &map, 0); return; }
        // FSR 1, or for sqrt(colour) every mode (a blit cannot square), as compute passes; then the blit; else the network
        // A blit of part of the input may sample the texels beside it (Vulkan clamps a blit's filter at the image's edges only): the bilinear or nearest pass instead, whose
        // taps stay inside the rectangle. Where that pass cannot run either, the network does: never the blit
        int crop_in = rc[0] || rc[1] || (uint32_t)rc[2] != (a ? a->w : 0) || (uint32_t)rc[3] != (a ? a->h : 0);
        if (fits && (mode == 2 || sq || crop_in) && ndsr_fsr(tin, tout, a, b, fb, sq, mode == 2 ? 0 : mode == 3 ? 2 : 1, rc)) { ndsr_done(b, VK_IMAGE_LAYOUT_GENERAL, rc, &map, 0); return; }
        if (fits && crop_in) {
          static uint64_t seen[16]; int k = 0; for (; k < 16 && seen[k] && seen[k] != sh[5]->key; k++) {}
          if (k < 16 && !seen[k]) { seen[k] = sh[5]->key; VLOG("NDSR network %016llx: no crop-aware pass ran for its %dx%d at %d,%d of %ux%u input (a blit could sample beside it): the network runs",
                                                             (unsigned long long)sh[5]->key, rc[2], rc[3], rc[0], rc[1], a->w, a->h); }
          goto ndsr_net;
        }
        if (fits && !sq && fmt_ok > 0 && a->f.vk == fa && b->f.vk == fb &&   // (a blit copies the images' own formats: only where they are the textures')
             (a->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) && (b->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
          VkImageLayout la = VK_IMAGE_LAYOUT_GENERAL, lb = VK_IMAGE_LAYOUT_GENERAL;
          vka_tex_id_view_rec(tin, g_cb, 1, 0, &la); vka_tex_id_view_rec(tout, g_cb, 1, 1, &lb);   // dim 1: 2D   // the layouts the images are kept in
          vka_barrier(g_cb);
          VkImageBlit bl = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{rc[0], rc[1], 0}, {rc[0] + rc[2], rc[1] + rc[3], 1}},   // the network's rectangles (ndsr_rects)
                            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{rc[4], rc[5], 0}, {rc[4] + rc[6], rc[5] + rc[7], 1}}};
          vk.vkCmdBlitImage(g_cb, a->img, la, b->img, lb, 1, &bl, mode == 3 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
          vka_barrier(g_cb);
          static uint32_t lw, lh, lo; if (a->w != lw || a->h != lh || b->w != lo) { lw = a->w; lh = a->h; lo = b->w; noted = 0; }   // logged again at every size change
          { static uint64_t seen[16]; int k = 0; for (; k < 16 && seen[k] && seen[k] != sh[5]->key; k++) {} if (k < 16 && !seen[k]) { seen[k] = sh[5]->key; VLOG("NDSR network %016llx replaced by a linear blit (%dx%d at %d,%d of %ux%u -> %dx%d at %d,%d of %ux%u)", (unsigned long long)sh[5]->key, rc[2], rc[3], rc[0], rc[1], a->w, a->h, rc[6], rc[7], rc[4], rc[5], b->w, b->h); } }
          if (noted++ < 1) VLOG("NDSR upscaler replaced by a linear blit: texture %d (%dx%d at %d,%d of %ux%u) -> image %d (%dx%d at %d,%d of %ux%u), layouts %d -> %d (DM_VK_NDSR=0: the network)", tin, rc[2], rc[3], rc[0], rc[1], a->w, a->h, tout, rc[6], rc[7], rc[4], rc[5], b->w, b->h, la, lb);
          ndsr_done(b, lb, rc, &map, 0);
          return;
        }
      } }
  ndsr_net:
    pipe_begin = g_cost ? cntvct() : 0;
    p = cs_pipe(sh[5], &lay, !vkps_single_buffer_writer(sh[5]->e, sh[5]->b, dp->x, dp->y, dp->z, dp->ind));   // (from the walk: the retyped pipeline or the base one, only the one dispatched)
    if (g_cost) g_cost->pipeline += cntvct() - pipe_begin;
    if (!p) { g_skipped++; if (vks_pipeline_counts(vka_pso_wait)) g_skip_dev[VKS_PIPELINE]++; return; }
    { int rc = vka_tbuf_recopy();   // DM_VK_TBUF_RECOPY (vka_tbuf.c)
      for (int i = 0; i < g_wk.n[5]; i++) if (g_wk.r[5][i].what == VKA_R_TEX && g_wk.r[5][i].tid && (rc ? vka_tex_id_is_buffer(g_wk.r[5][i].tid) : vka_tbuf_pending(g_wk.r[5][i].tid, g_wk.r[5][i].dim))) {
          if (rc) vka_tbuf_refresh_force(g_wk.r[5][i].tid, g_wk.r[5][i].dim, g_cb);
          else vka_tbuf_refresh(g_wk.r[5][i].tid, g_wk.r[5][i].dim, g_cb);   // buffer textures read as images: their copies (vka_tbuf.c; no pass is open)
      } }
    first_store_write writes[DMSH_VK_FIRST_STORE_MAX];
    unsigned first_count = first_store_prepare(d, dp, sh[5], writes, &c0);
    if (!bind_sets(d, sh, &lay, VK_PIPELINE_BIND_POINT_COMPUTE, &c0)) { g_skipped++; return; }
    if (dp->ind && c0.buf) {   // the group counts the GPU wrote, into c0's dispatch words before the dispatch reads them (nvn_mtl.m g_c0_dim_buf); NVN2 reads them at c0 + 4 too
        vka_disp_settle(g_cb);   // (a copy: after the dispatches before it, as before; "Dispatch order")
        VkBufferCopy c[2] = {{io, c0.off + DMSH_C0_DISPATCH, 12}, {io, c0.off + DMSH_C0_DISPATCH_NVN2, 12}};
        vk.vkCmdCopyBuffer(g_cb, ib, c0.buf, d->b.nvn2 ? 2 : 1, c);
        vka_barrier(g_cb);
    }
    // DM_VK_DISPATCH_LOG=1: one line per dispatch (its index in the submission's run of dispatches since the last log reset, key, groups, workgroup, shared memory, flags);
    // DM_VK_DISPATCH_SKIP=<from>[,<to>]: dispatches from..to (default: to the end) are recorded without their vkCmdDispatch, to find the one that writes a wrong picture
    uint64_t vka_frame(void); static unsigned long long nd; static uint64_t fr = ~0ull; static int lg; if (vka_frame() != fr) { fr = vka_frame(); lg = (int)VKA_ENV("DM_VK_DISPATCH_LOG", 0); nd = 0; }
    unsigned long long di = nd++; int skip = dispatch_skip(di, sh);
    if (lg) VLOG("dispatch %llu: %016llx groups %d,%d,%d%s local %u,%u,%u shared %u flags %#x%s", di, (unsigned long long)sh[5]->key, dp->x, dp->y, dp->z, dp->ind ? " (indirect)" : "",
                 sh[5]->e->local[0], sh[5]->e->local[1], sh[5]->e->local[2], sh[5]->e->shared, sh[5]->e->flags, skip ? " SKIPPED" : "");
    if (skip) { vka_barrier(g_cb); g_dispatches++; return; }
    if (vka_gp_active) vka_gp_note('c', sh[5]->key, 0, dp->ind ? 0 : (uint64_t)(dp->x > 0 ? dp->x : 0) * (uint64_t)(dp->y > 0 ? dp->y : 0) * (uint64_t)(dp->z > 0 ? dp->z : 0));
    vka_rw_pre(g_cb);   // DM_VK_RANGE_WATCH
    first_store_record(writes, first_count);
    vka_crumb(g_cb, CR_DISPATCH, sh[5]->key);   // DM_VK_CRUMBS=2
    vk.vkCmdBindPipeline(g_cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    if (dp->ind) vk.vkCmdDispatchIndirect(g_cb, ib, io);
    else if (dp->x > 0 && dp->y > 0 && dp->z > 0) {
        if (sb && (uint64_t)dp->x * dp->y * dp->z > ns) spill_dispatch((uint32_t)dp->x, (uint32_t)dp->y, (uint32_t)dp->z, ns);
        else vk.vkCmdDispatch(g_cb, (uint32_t)dp->x, (uint32_t)dp->y, (uint32_t)dp->z);
    }
    disp_count(sh[5]->key, dp->caller, dp->ind ? 0 : (uint64_t)(dp->x > 0 ? dp->x : 0) * (uint64_t)(dp->y > 0 ? dp->y : 0) * (uint64_t)(dp->z > 0 ? dp->z : 0));
    if (sb || vka_nan_on() || VKA_ENV("DM_VK_DISPATCH_ORDER", 0)) vka_barrier(g_cb);   // (a spill: frees the shared memory spill buffer for the next dispatch)
    else {   // "Dispatch order": recorded before the next GPU work that is not a dispatch, unless a barrier comes first
        VkCommandBuffer was = atomic_exchange(&vka_disp_pend, g_cb);
        if (was == g_cb) g_disp_saved++;   // the one the dispatch before this one left: never recorded
    }
    vka_rw_point(g_cb, 'd', sh[5]->key, 0, 0);
    if (vka_nan_on()) {   // DM_VK_NANSCAN: the storage images this dispatch wrote
        vka_img *ims[32]; int m = 0;
        for (int i = 0; i < g_wk.n[5] && m < 32; i++) if (g_wk.r[5][i].what == VKA_R_IMG && g_wk.r[5][i].tid) ims[m++] = vka_tex_id_img(g_wk.r[5][i].tid, g_cb);
        vka_nan_dispatch(g_cb, sh[5]->key, ims, m);
    }
    g_dispatches++;
}
void vka_draw_stats(uint64_t *draws, uint64_t *skipped, uint64_t *dispatches, uint64_t *pipelines) {
    if (draws) *draws = g_draws; if (skipped) *skipped = g_skipped; if (dispatches) *dispatches = g_dispatches; if (pipelines) *pipelines = 0;
}
// The device-caused skips by cause, the draws and dispatches that ran and every other skip (vka_skipwarn.h), for the skipped-work warning (vka_exec.c mtl_set_frame)
void vka_draw_skips(uint64_t dev[VKS_N], uint64_t *work, uint64_t *other) {
    uint64_t t = 0; for (int i = 0; i < VKS_N; i++) { dev[i] = g_skip_dev[i]; t += dev[i]; }
    *work = g_draws + g_dispatches; *other = g_skipped > t ? g_skipped - t : 0;
}
#endif
