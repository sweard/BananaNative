// SPIR-V rewrites the replay makes at pipeline time (plain C, no Vulkan: unit-tested on the Mac by dm/host/tests/t_android_spvpatch.c).
//
// vka_spv_vin_retype: vertex inputs fed integer formats. The translator declares every vertex input a vec4 of floats (the library's vin_types say float for all of
// Donkey Kong Bananza's 65,846 inputs) and a shader that uses one as integer bits bit-casts it. On Maxwell an attribute of an integer format (UINT8 … SINT32) puts the
// integer, widened by its own sign, into the 32-bit register the shader reads, so those bits are what the bit-cast must see (bone indices, packed data). Vulkan gives a float
// input only a float, normalized or scaled format, and a USCALED stand-in hands the shader the bits of 5.0 instead of 5. So for a pipeline whose integer attributes feed float
// inputs, the vertex module is rewritten: those inputs become uvec4 / ivec4 (Input variables of the integer vector type), and each load of one, or of a component through an
// access chain, is followed by an OpBitcast back to the float type the body expects. The bits are then Maxwell's, and the attribute keeps its own integer format.
// nvn_mtl.m reaches the same bits by converting such attributes on the CPU into float32 bits (vconv_int); the Apple chain's dmsh_vin is the reverse case (integer inputs fed float formats).
#include "vka_spvpatch.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

enum { OpExtInstImport = 11, OpExtInst = 12, OpName = 5, OpMemberName = 6, OpEntryPoint = 15, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypePointer = 32, OpFunction = 54,
       OpVariable = 59, OpLoad = 61, OpAccessChain = 65, OpInBoundsAccessChain = 66, OpDecorate = 71, OpMemberDecorate = 72, OpBitcast = 124,
       OpDecorateId = 332, OpDecorateString = 5632, OpMemberDecorateString = 5633 };
enum { DecLocation = 30, SCInput = 1 };
enum { OpConstantFalse = 42, OpSpecConstantTrue = 48, OpSpecConstantFalse = 49, OpSpecConstant = 50, OpSpecConstantComposite = 51, OpSpecConstantOp = 52, DecSpecId = 1 };

typedef struct { uint32_t *w; size_t n, cap; } vec_t;
static int put(vec_t *v, uint32_t x) {
    if (v->n == v->cap) { size_t c = v->cap ? 2 * v->cap : 4096; uint32_t *p = realloc(v->w, c * 4); if (!p) return 0; v->w = p; v->cap = c; }
    v->w[v->n++] = x; return 1;
}
static int put_n(vec_t *v, const uint32_t *x, size_t n) { for (size_t i = 0; i < n; i++) if (!put(v, x[i])) return 0; return 1; }

uint32_t *vka_spv_vin_retype(const uint32_t *w, size_t nw, uint32_t umask, uint32_t smask, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *cls = NULL; vec_t o = {0};   // cls[id]: 0 untouched, 1 a retyped input or a chain into one, as uint, 2 as int (bit 4: the id is a pointer to a vec4)
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if (!(cls = calloc(bound, 4))) { snprintf(err, errn, "out of memory"); return NULL; }
    if ((umask | smask) == 0 || (umask & smask)) FAIL("no input, or an input both uint and int");
    // Pass 1: locations, the types, the Input variables
    uint32_t *loc = calloc(bound, 4); if (!loc) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, t_u32 = 0, t_i32 = 0, t_v4f = 0, t_v4u = 0, t_v4i = 0, p_in_v4f = 0;
    uint32_t p_in[2][2] = {{0}};   // [uint/int][scalar/vec4] Input pointers that exist
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { free(loc); FAIL("bad instruction at word %zu", i); }
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound) loc[w[i + 1]] = w[i + 3];
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32) t_f32 = w[i + 1];
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) { if (w[i + 3]) t_i32 = w[i + 1]; else t_u32 = w[i + 1]; }
        else if (op == OpTypeVector && len >= 4 && w[i + 3] == 4) {
            if (w[i + 2] == t_f32 && t_f32) t_v4f = w[i + 1]; else if (w[i + 2] == t_u32 && t_u32) t_v4u = w[i + 1]; else if (w[i + 2] == t_i32 && t_i32) t_v4i = w[i + 1]; }
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCInput) {
            uint32_t t = w[i + 3];
            if (t == t_v4f && t) p_in_v4f = w[i + 1];
            for (int c = 0; c < 2; c++) { if (t == (c ? t_i32 : t_u32) && t) p_in[c][0] = w[i + 1]; if (t == (c ? t_v4i : t_v4u) && t) p_in[c][1] = w[i + 1]; }
        }
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    if (!t_f32 || !t_v4f || !p_in_v4f) { free(loc); FAIL("no vec4 float input type"); }
    // New ids for the types the module lacks
    uint32_t nb = bound;
    int need_c[2] = {(umask != 0), (smask != 0)};
    uint32_t t_s[2] = {t_u32, t_i32}, t_v[2] = {t_v4u, t_v4i};
    uint32_t mk_s[2] = {0}, mk_v[2] = {0}, mk_p[2][2] = {{0}};
    for (int c = 0; c < 2; c++) if (need_c[c]) {
        if (!t_s[c]) t_s[c] = mk_s[c] = nb++;
        if (!t_v[c]) t_v[c] = mk_v[c] = nb++;
        if (!p_in[c][0]) p_in[c][0] = mk_p[c][0] = nb++;
        if (!p_in[c][1]) p_in[c][1] = mk_p[c][1] = nb++;
    }
    // The input variables to retype: Location in a mask, type pointer-to-vec4-float
    uint32_t moved[32]; int nmoved = 0, found = 0;
    for (size_t i = 5; i < first_fn;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpVariable && len >= 4 && w[i + 3] == SCInput && w[i + 2] < bound && w[i + 1] == p_in_v4f) {
            uint32_t id = w[i + 2], l = loc[id];
            if (l < 32 && ((umask | smask) >> l & 1)) { cls[id] = (umask >> l & 1 ? 1 : 2) | 16; if (nmoved < 32) moved[nmoved++] = id; found |= 1u << l; }
        }
        i += len;
    }
    free(loc);
    if ((uint32_t)found != (umask | smask)) FAIL("inputs %#x are not vec4 float Input variables", (umask | smask) & ~(uint32_t)found);
    // Pass 2: copy, retyping. The globals up to the first function, minus the moved variables; then the new types and the variables; then the functions
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            for (int c = 0; c < 2; c++) if (need_c[c]) {
                if (mk_s[c]) { uint32_t x[4] = {4u << 16 | OpTypeInt, mk_s[c], 32, (uint32_t)c}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                if (mk_v[c]) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_v[c], t_s[c], 4}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                if (mk_p[c][0]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_p[c][0], SCInput, t_s[c]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                if (mk_p[c][1]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_p[c][1], SCInput, t_v[c]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int k = 0; k < nmoved; k++) { uint32_t x[4] = {4u << 16 | OpVariable, p_in[(cls[moved[k]] & 3) - 1][1], moved[k], SCInput}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
        }
        if (op == OpVariable && len >= 4 && w[i + 2] < bound && cls[w[i + 2]] && i < first_fn) { i += len; continue; }   // re-emitted above
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            int c = (cls[w[i + 3]] & 3) - 1; uint32_t rt = w[i + 1], r = w[i + 2];
            // The chain's result: a component (pointer to float) or the vector itself (no index)
            if (r >= bound) FAIL("bad id");
            int vec = len == 4;
            if (!vec && len != 5) FAIL("an access chain of %u indexes into a retyped input", len - 4);
            (void)rt;
            cls[r] = (uint32_t)(c + 1) | (vec ? 16 : 0);
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = p_in[c][vec];
            i += len; continue;
        }
        if (op == OpLoad && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            int c = (cls[w[i + 3]] & 3) - 1, vec = (cls[w[i + 3]] & 16) != 0;
            uint32_t ft = w[i + 1], r = w[i + 2], tmp = nb++;
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = vec ? t_v[c] : t_s[c]; o.w[o.n - len + 2] = tmp;
            uint32_t x[4] = {4u << 16 | OpBitcast, ft, r, tmp}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            i += len; continue;
        }
        // Any other use of a retyped variable or chain (a call argument, a copy): not understood, refused. Debug names, decorations and the entry point's interface are fine
        if (op != OpName && op != OpMemberName && op != OpEntryPoint && op != OpDecorate && op != OpMemberDecorate && op != OpDecorateId && op != OpDecorateString && op != OpMemberDecorateString
            && i >= first_fn)
            for (uint32_t k = 1; k < len; k++) if (!(op == OpExtInst && k == 4) && w[i + k] < bound && cls[w[i + k]] && op != OpVariable) FAIL("opcode %u uses a retyped input (id %u)", op, w[i + k]);
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(cls);
    *out_nw = o.n; return o.w;
fail:
    free(cls); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_subgroup_single: subgroup operations in a stage the device has none for. The Adreno 840 lists subgroup operations for the fragment and compute stages only
// (VkPhysicalDeviceSubgroupProperties::supportedStages 0xf0), and the translator emits them wherever the Maxwell code votes or shuffles: in Donkey Kong Bananza four geometry
// shaders (the terrain's culling shader 5d537f7630ec3671 among them) count each warp's surviving triangles with a ballot, let one lane add them to the chunk's indirect draw
// record and hand the base to the others with a shuffle. The driver takes the module and gives no meaningful lanes, so triangles were dropped or written over each other:
// black holes in the cave walls. Rewritten as subgroups of one invocation, which every warp-level algorithm must already handle (a warp with one active lane): the
// invocation's id is 0, the subgroup size 1, a ballot is its predicate in bit 0, the equal / less-or-equal / greater-or-equal masks are bit 0, the less / greater masks 0,
// a shuffle or broadcast returns its own value, all / any return the predicate, all-equal and elect true. Ballot counts, finds and inverse ballots are refused (none met)
enum { OpTypeBool = 20, OpConstantTrue = 41, OpConstant = 43, OpConstantComposite = 44, OpCompositeConstruct = 80, OpCopyObject = 83, OpSelect = 169,
       OpGNUElect = 333, OpGNUAll = 334, OpGNUAny = 335, OpGNUAllEqual = 336, OpGNUBroadcast = 337, OpGNUBroadcastFirst = 338, OpGNUBallot = 339,
       OpGNUShuffle = 345, OpGNUShuffleXor = 346, OpGNUShuffleUp = 347, OpGNUShuffleDown = 348 };
enum { DecBuiltIn = 11, BISubgroupSize = 36, BISubgroupLocalInvocationId = 41, BIEq = 4416, BIGe = 4417, BIGt = 4418, BILe = 4419, BILt = 4420 };
static int bi_kind(uint32_t b) {   // 1 = value 0 (id, lt, gt), 2 = value 1 (size, eq, le, ge), 0 = not a subgroup built-in
    switch (b) { case BISubgroupLocalInvocationId: case BILt: case BIGt: return 1; case BISubgroupSize: case BIEq: case BILe: case BIGe: return 2; default: return 0; }
}
int vka_spv_subgroup_rows(const uint32_t *w, size_t nw) {
    enum { BINumSubgroups = 38, BISubgroupId = 40 };
    if (nw < 5 || w[0] != 0x07230203) return 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) return 0;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && (w[i + 3] == BINumSubgroups || w[i + 3] == BISubgroupId)) return 1;
        if (op == OpFunction) return 0;   // decorations come before the functions
        i += len;
    }
    return 0;
}
uint32_t *vka_spv_subgroup_single(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint8_t *bi = NULL, *chain = NULL; int32_t *cval = NULL; vec_t o = {0}; *changed = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3], nb = bound;
    bi = calloc(bound, 1); chain = calloc(bound, 1); cval = malloc((size_t)bound * 4);
    if (!bi || !chain || !cval) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) cval[i] = -1;
    uint32_t t_u32 = 0, t_v4u = 0, t_bool = 0; size_t first_fn = nw; int any = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 1] < bound && bi_kind(w[i + 3])) bi[w[i + 1]] = (uint8_t)bi_kind(w[i + 3]) | (w[i + 3] >= BIEq ? 4 : 0);   // bit 2: a vec4 mask
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32 && !w[i + 3]) t_u32 = w[i + 1];
        else if (op == OpTypeBool && len >= 2) t_bool = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 3] == 4 && w[i + 2] == t_u32 && t_u32) t_v4u = w[i + 1];
        else if (op == OpConstant && len >= 4 && w[i + 2] < bound) cval[w[i + 2]] = (int32_t)w[i + 3];
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        else if (op >= OpGNUElect && op <= OpGNUShuffleDown) any = 1;
        i += len;
    }
    for (uint32_t i = 0; i < bound && !any; i++) any = bi[i] != 0;
    if (!any) { free(bi); free(chain); free(cval); return NULL; }   // nothing to do
    if (!t_u32) FAIL("no 32-bit unsigned type");
    uint32_t mk_v4 = t_v4u ? 0 : nb++, mk_bool = t_bool ? 0 : nb++; if (!t_v4u) t_v4u = mk_v4; if (!t_bool) t_bool = mk_bool;
    uint32_t c0 = nb++, c1 = nb++, cv0 = nb++, cv1 = nb++, ctrue = nb++;   // uint 0, uint 1, uvec4(0), uvec4(1, 0, 0, 0), true
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            if (mk_bool) { uint32_t x[2] = {2u << 16 | OpTypeBool, mk_bool}; if (!put_n(&o, x, 2)) FAIL("out of memory"); }
            if (mk_v4) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_v4, t_u32, 4}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            uint32_t x[] = {4u << 16 | OpConstant, t_u32, c0, 0, 4u << 16 | OpConstant, t_u32, c1, 1, 7u << 16 | OpConstantComposite, t_v4u, cv0, c0, c0, c0, c0,
                            7u << 16 | OpConstantComposite, t_v4u, cv1, c1, c0, c0, c0, 3u << 16 | OpConstantTrue, t_bool, ctrue};
            if (!put_n(&o, x, sizeof x / 4)) FAIL("out of memory");
        }
        if (i >= first_fn) {
            if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && bi[w[i + 3]]) {   // a component of a mask
                if (len != 5 || w[i + 4] >= bound || cval[w[i + 4]] < 0) FAIL("an access chain into a subgroup mask with a non-constant index");
                int k = bi[w[i + 3]] & 3; chain[w[i + 2]] = (uint8_t)(k == 2 && cval[w[i + 4]] == 0 ? 2 : 1);   // bit 0 only for eq / le / ge
                i += len; continue;   // dropped: its loads become constants
            }
            if (op == OpLoad && len >= 4 && w[i + 3] < bound && (bi[w[i + 3]] || chain[w[i + 3]])) {
                uint32_t v = chain[w[i + 3]] ? (chain[w[i + 3]] == 2 ? c1 : c0) : (bi[w[i + 3]] & 4) ? ((bi[w[i + 3]] & 3) == 2 ? cv1 : cv0) : ((bi[w[i + 3]] & 3) == 2 ? c1 : c0);
                uint32_t x[4] = {4u << 16 | OpCopyObject, w[i + 1], w[i + 2], v}; if (!put_n(&o, x, 4)) FAIL("out of memory");
                i += len; *changed = 1; continue;
            }
            if (op >= OpGNUElect && op <= OpGNUShuffleDown) {
                uint32_t rt = w[i + 1], r = w[i + 2], v;
                switch (op) {
                case OpGNUElect: case OpGNUAllEqual: v = ctrue; break;
                case OpGNUAll: case OpGNUAny: case OpGNUBroadcast: case OpGNUBroadcastFirst: case OpGNUShuffle: case OpGNUShuffleXor: case OpGNUShuffleUp: case OpGNUShuffleDown:
                    if (len < 5) FAIL("short subgroup instruction %u", op);
                    v = w[i + 4]; break;
                case OpGNUBallot: {
                    if (len < 5 || rt != t_v4u) FAIL("a ballot of an unexpected type");
                    uint32_t tmp = nb++;
                    uint32_t x[] = {6u << 16 | OpSelect, t_u32, tmp, w[i + 4], c1, c0, 7u << 16 | OpCompositeConstruct, t_v4u, r, tmp, c0, c0, c0};
                    if (!put_n(&o, x, sizeof x / 4)) FAIL("out of memory");
                    i += len; *changed = 1; continue; }
                default: FAIL("subgroup instruction %u not rewritten", op);
                }
                uint32_t x[4] = {4u << 16 | OpCopyObject, rt, r, v}; if (!put_n(&o, x, 4)) FAIL("out of memory");
                i += len; *changed = 1; continue;
            }
        }
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(bi); free(chain); free(cval);
    *out_nw = o.n; return o.w;
fail:
    free(bi); free(chain); free(cval); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_gs_claim: a geometry shader that writes memory, made to write it once per primitive. The Adreno 840 runs a geometry shader several times for each primitive (three
// times for a triangle in and three vertices out, counted with an atomic add per gl_PrimitiveIDIn), each run executing the whole body: whatever the shader writes to memory
// is written that many times. Donkey Kong Bananza's terrain culling shader 5d537f7630ec3671 added each surviving triangle 3 times to its chunk's indirect draw record and wrote
// its indices 3 times, past the chunk's index buffer into the next chunk's: black holes in the cave walls. Vulkan says nothing of how many times a geometry shader runs, so the
// module claims its primitive first: one word per primitive in a storage buffer the replay binds at set 0 binding `binding` (VKA_GS_CLAIM_BINDING, zeroed for each draw), set by an atomic exchange
// at gl_PrimitiveIDIn; only the run that finds it 0 writes memory. Every store and copy into Uniform / StorageBuffer / PhysicalStorageBuffer / Image memory, image write and
// atomic is put under that condition (its block split around it); the other runs see an atomic's result as the memory's value (a compare-exchange its comparator, so a
// compare-exchange loop ends). What the shader emits is left alone: every run emits as before. Returns the count of memory writes (0: nothing to do, *out NULL), -1 with err
// on failure; with out and a count above 0, the rewritten module (malloc'd, *out_nw words)
enum { OpUndef = 1, OpExecutionMode = 16, OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypeForwardPointer = 39,
       OpFunctionEnd = 56, OpFunctionParameter = 55, OpImageTexelPointer = 60, OpStore = 62, OpCopyMemory = 63, OpCopyMemorySized = 64, OpPtrAccessChain = 67,
       OpInBoundsPtrAccessChain = 70, OpImageWrite = 99, OpConvertUToPtr = 120, OpIEqual = 170, OpPhi = 245, OpLoopMerge = 246, OpSelectionMerge = 247, OpLabel = 248,
       OpBranch = 249, OpBranchConditional = 250, OpSwitch = 251, OpKill = 252, OpReturn = 253, OpReturnValue = 254, OpUnreachable = 255, OpTerminateInvocation = 4416,
       OpAtomicStore = 228, OpAtomicExchange = 229, OpAtomicCompareExchange = 230, OpAtomicCompareExchangeWeak = 231, OpAtomicXor = 242,
       OpAtomicFMinEXT = 5614, OpAtomicFMaxEXT = 5615, OpAtomicFAddEXT = 6035, OpDecorationGroup = 73, OpGroupDecorate = 74, OpGroupMemberDecorate = 75 };
enum { SCUniform = 2, SCPrivate = 6, SCImage = 11, SCStorageBuffer = 12, SCPhysicalStorageBuffer = 5349, DecBufferBlock = 3, DecArrayStride = 6, DecOffset = 35,
       DecBinding = 33, DecDescriptorSet = 34, BIPrimitiveId = 7 };
static int sc_mem(uint32_t sc) { return sc == SCUniform || sc == SCImage || sc == SCStorageBuffer || sc == SCPhysicalStorageBuffer; }

// A single GLCompute entry point whose only block immediately returns.
int vka_spv_compute_empty(const uint32_t *w, size_t nw) {
    enum { OpNop = 0, OpLine = 8, OpNoLine = 317, ModelCompute = 5 };
    if (nw < 5 || w[0] != 0x07230203) return 0;
    uint32_t entry = 0;
    unsigned body = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        if (!len || len > nw - i) return 0;
        if (op == OpEntryPoint) {
            if (entry || body || len < 4 || w[i + 1] != ModelCompute || !w[i + 2] || w[i + 2] >= w[3]) return 0;
            entry = w[i + 2];
        } else if (op == OpFunction) {
            if (body || !entry || len != 5 || w[i + 2] != entry) return 0;
            body = 1;
        } else if ((op == OpLine && len == 4) || ((op == OpNoLine || op == OpNop) && len == 1)) {
            // Debug locations and padding do not execute.
        } else if (body) {
            if (body == 1 && op == OpLabel && len == 2) body++;
            else if (body == 2 && op == OpReturn && len == 1) body++;
            else if (body == 3 && op == OpFunctionEnd && len == 1) body++;
            else return 0;
        }
        i += len;
    }
    return body == 4;
}

static int is_term(uint32_t op) { return op == OpBranch || op == OpBranchConditional || op == OpSwitch || op == OpKill || op == OpReturn || op == OpReturnValue || op == OpUnreachable || op == OpTerminateInvocation; }
static int is_annot(uint32_t op) { return op == OpDecorate || op == OpMemberDecorate || op == OpDecorationGroup || op == OpGroupDecorate || op == OpGroupMemberDecorate || op == OpDecorateId || op == OpDecorateString || op == OpMemberDecorateString; }
// One pass of the rewrite, run twice: the first records in rec where each split block of the input ends, the second gives that to the phis (last) that name such a block
// as their parent (the new ids are the same in both passes)
static int claim_pass(const uint32_t *w, size_t nw, uint32_t binding, const uint32_t *last, uint32_t *rec, vec_t *o, int *found, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t bound = w[3], nb = bound;
    // From SPIR-V 1.4 (a module vka_spv_no_int64 moved to 1.5) the claim buffer is a Block in the StorageBuffer class (BufferBlock is gone) and the entry point lists it and the
    // guard variable (every global it uses); before, a BufferBlock in the Uniform class
    const int v14 = w[1] >= 0x10400; const uint32_t scb = v14 ? SCStorageBuffer : SCUniform, blk = v14 ? 2u /* Block */ : DecBufferBlock;
    uint32_t *psc = calloc(bound, 4), *ty = calloc(bound, 4);   // psc[pointer type]: storage class + 1; ty[id]: the type of a pointer-valued id
    if (!psc || !ty) FAIL("out of memory");
    uint32_t t_bool = 0, t_u32 = 0, t_i32 = 0, p_in_i32 = 0, p_priv_bool = 0, p_uni_u32 = 0, main_fn = 0, prim_var = 0;
    size_t first_fn = nw, first_annot = nw, ep_at = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if ((op == OpTypePointer || op == OpTypeForwardPointer) && len >= 3 && w[i + 1] < bound) psc[w[i + 1]] = w[i + 2] + 1;
        if (op == OpTypePointer && len >= 4) {
            if (w[i + 2] == SCInput && w[i + 3] && w[i + 3] == t_i32) p_in_i32 = w[i + 1];
            if (w[i + 2] == SCPrivate && w[i + 3] && w[i + 3] == t_bool) p_priv_bool = w[i + 1];
            if (w[i + 2] == scb && w[i + 3] && w[i + 3] == t_u32) p_uni_u32 = w[i + 1];
        }
        else if ((op == OpVariable || op == OpAccessChain || op == OpInBoundsAccessChain || op == OpPtrAccessChain || op == OpInBoundsPtrAccessChain || op == OpConvertUToPtr ||
                  op == OpBitcast || op == OpCopyObject || op == OpImageTexelPointer || op == OpFunctionParameter) && len >= 3 && w[i + 2] < bound) ty[w[i + 2]] = w[i + 1];
        if (op == OpTypeBool) t_bool = w[i + 1];
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) { if (w[i + 3]) t_i32 = w[i + 1]; else t_u32 = w[i + 1]; }
        else if (op == OpEntryPoint && len >= 3) { if (main_fn) FAIL("more than one entry point"); main_fn = w[i + 2]; ep_at = i; }
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BIPrimitiveId) prim_var = w[i + 1];
        else if (op == OpExecutionMode && len >= 4 && w[i + 2] == 0 && w[i + 3] > 1) FAIL("%u invocations a primitive: they would share its claim", w[i + 3]);   // Invocations
        if (is_annot(op) && first_annot == nw) first_annot = i;
        if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    if (!main_fn || first_fn == nw || !t_u32) FAIL("no entry point, function or 32-bit unsigned type");
    if (first_annot > first_fn) first_annot = first_fn;
    if (prim_var && (!p_in_i32 || ty[prim_var] != p_in_i32)) FAIL("a PrimitiveId input that is not a 32-bit int");
    // New ids: types missing, the claim buffer's types and variable, the constants, the guard variable
    uint32_t mk_bool = t_bool ? 0 : nb++, mk_i32 = t_i32 ? 0 : nb++; if (!t_bool) t_bool = mk_bool; if (!t_i32) t_i32 = mk_i32;
    uint32_t mk_pin = p_in_i32 && !mk_i32 ? 0 : nb++, mk_ppb = p_priv_bool && !mk_bool ? 0 : nb++, mk_pu = p_uni_u32 ? 0 : nb++;
    if (mk_pin) p_in_i32 = mk_pin; if (mk_ppb) p_priv_bool = mk_ppb; if (mk_pu) p_uni_u32 = mk_pu;
    uint32_t mk_prim = prim_var ? 0 : nb++; if (!prim_var) prim_var = mk_prim;
    uint32_t rta = nb++, st = nb++, pst = nb++, cvar = nb++, c0 = nb++, c1 = nb++, gvar = nb++;
    if (!put_n(o, w, 5)) FAIL("out of memory");
    uint32_t cur = 0, cur_orig = 0; int in_fn = 0, in_main_entry = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == ep_at) {   // the PrimitiveId input joins the interface, and from 1.4 the claim buffer and the guard
            size_t at = o->n;
            if (!put_n(o, in, len) || (mk_prim && !put(o, prim_var)) || (v14 && (!put(o, cvar) || !put(o, gvar)))) FAIL("out of memory");
            o->w[at] = (uint32_t)(o->n - at) << 16 | OpEntryPoint; i += len; continue;
        }
        if (i == first_annot) {
            uint32_t x[] = {4u << 16 | OpDecorate, rta, DecArrayStride, 4, 3u << 16 | OpDecorate, st, blk, 5u << 16 | OpMemberDecorate, st, 0, DecOffset, 0,
                            4u << 16 | OpDecorate, cvar, DecDescriptorSet, 0, 4u << 16 | OpDecorate, cvar, DecBinding, binding};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
            if (mk_prim) { uint32_t y[] = {4u << 16 | OpDecorate, mk_prim, DecBuiltIn, BIPrimitiveId}; if (!put_n(o, y, 4)) FAIL("out of memory"); }
        }
        if (i == first_fn) {
            if (mk_bool) { uint32_t x[] = {2u << 16 | OpTypeBool, mk_bool}; if (!put_n(o, x, 2)) FAIL("out of memory"); }
            if (mk_i32) { uint32_t x[] = {4u << 16 | OpTypeInt, mk_i32, 32, 1}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            if (mk_pin) { uint32_t x[] = {4u << 16 | OpTypePointer, mk_pin, SCInput, t_i32}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            if (mk_ppb) { uint32_t x[] = {4u << 16 | OpTypePointer, mk_ppb, SCPrivate, t_bool}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            if (mk_pu) { uint32_t x[] = {4u << 16 | OpTypePointer, mk_pu, scb, t_u32}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            if (mk_prim) { uint32_t x[] = {4u << 16 | OpVariable, p_in_i32, mk_prim, SCInput}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            uint32_t x[] = {3u << 16 | OpTypeRuntimeArray, rta, t_u32, 3u << 16 | OpTypeStruct, st, rta, 4u << 16 | OpTypePointer, pst, scb, st,
                            4u << 16 | OpVariable, pst, cvar, scb, 4u << 16 | OpConstant, t_u32, c0, 0, 4u << 16 | OpConstant, t_u32, c1, 1,
                            4u << 16 | OpVariable, p_priv_bool, gvar, SCPrivate};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
        }
        if (op == OpFunction) { in_fn = 1; in_main_entry = w[i + 2] == main_fn ? 1 : 0; }
        else if (op == OpFunctionEnd) in_fn = 0;
        if (op == OpLabel) { cur = cur_orig = w[i + 1]; if (!put_n(o, in, len)) FAIL("out of memory"); i += len; continue; }
        if (in_main_entry == 1 && op != OpVariable && cur) {   // the claim, after the entry block's variables
            uint32_t pid = nb++, ptr = nb++, old = nb++, first = nb++;
            uint32_t x[] = {4u << 16 | OpLoad, t_i32, pid, prim_var, 6u << 16 | OpAccessChain, p_uni_u32, ptr, cvar, c0, pid,
                            7u << 16 | OpAtomicExchange, t_u32, old, ptr, c1, c0, c1, 5u << 16 | OpIEqual, t_bool, first, old, c0, 3u << 16 | OpStore, gvar, first};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
            in_main_entry = 2;
        }
        if (op == OpPhi && last) {   // a parent block that was split ends in its last piece
            if (!put_n(o, in, 3)) FAIL("out of memory");
            for (uint32_t k = 3; k + 1 < len; k += 2) { uint32_t par = in[k + 1]; if (!put(o, in[k]) || !put(o, par < bound && last[par] ? last[par] : par)) FAIL("out of memory"); }
            i += len; continue;
        }
        #define SC(id) ((id) < bound && ty[id] < bound && psc[ty[id]] ? psc[ty[id]] - 1 : 0u)
        int drop = 0, atomic = 0;
        if (in_fn && (op == OpStore || op == OpCopyMemory || op == OpCopyMemorySized || op == OpAtomicStore) && len >= 2 && sc_mem(SC(in[1]))) drop = 1;
        else if (in_fn && op == OpImageWrite) drop = 1;
        else if (in_fn && ((op >= OpAtomicExchange && op <= OpAtomicXor) || op == OpAtomicFMinEXT || op == OpAtomicFMaxEXT || op == OpAtomicFAddEXT) && len >= 4 && sc_mem(SC(in[3]))) atomic = 1;
        if (drop || atomic) {
            (*found)++;
            for (size_t j = i; j < nw;) { uint32_t oj = w[j] & 0xffff; if (oj == OpLoopMerge) FAIL("a memory write in a loop header block"); if (is_term(oj)) break; j += w[j] >> 16; }
            uint32_t g = nb++, a = nb++, l = nb++, fb = 0;
            if (atomic) {
                uint32_t sc = SC(in[3]);
                if ((op == OpAtomicCompareExchange || op == OpAtomicCompareExchangeWeak) && len >= 9) fb = in[8];
                else { fb = nb++;
                    if (sc == SCImage) { uint32_t x[] = {3u << 16 | OpUndef, in[1], fb}; if (!put_n(o, x, 3)) FAIL("out of memory"); }
                    else if (sc == SCPhysicalStorageBuffer) { uint32_t x[] = {6u << 16 | OpLoad, in[1], fb, in[3], 2, 4}; if (!put_n(o, x, 6)) FAIL("out of memory"); }   // Aligned 4
                    else { uint32_t x[] = {4u << 16 | OpLoad, in[1], fb, in[3]}; if (!put_n(o, x, 4)) FAIL("out of memory"); } }
            }
            uint32_t x[] = {4u << 16 | OpLoad, t_bool, g, gvar, 3u << 16 | OpSelectionMerge, l, 0, 4u << 16 | OpBranchConditional, g, a, l, 2u << 16 | OpLabel, a};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
            if (atomic) { uint32_t r = in[2]; if (!put(o, in[0]) || !put(o, in[1]) || !put(o, nb) || !put_n(o, in + 3, len - 3)) FAIL("out of memory");
                uint32_t ra = nb++, y[] = {2u << 16 | OpBranch, l, 2u << 16 | OpLabel, l, 7u << 16 | OpPhi, in[1], r, ra, a, fb, cur};
                if (!put_n(o, y, sizeof y / 4)) FAIL("out of memory"); }
            else { if (!put_n(o, in, len)) FAIL("out of memory"); uint32_t y[] = {2u << 16 | OpBranch, l, 2u << 16 | OpLabel, l}; if (!put_n(o, y, 4)) FAIL("out of memory"); }
            cur = l; if (rec && cur_orig < bound) rec[cur_orig] = l;
            i += len; continue;
        }
        #undef SC
        if (!put_n(o, in, len)) FAIL("out of memory");
        i += len;
    }
    o->w[3] = nb;
    free(psc); free(ty);
    return 0;
fail:
    free(psc); free(ty);
    return -1;
#undef FAIL
}
int vka_spv_gs_claim(const uint32_t *w, size_t nw, uint32_t binding, uint32_t **out, size_t *out_nw, char *err, size_t errn) {
    if (out) *out = NULL;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return -1; }
    uint32_t *rec = calloc(w[3], 4); vec_t o = {0}; int found = 0;
    if (!rec) { snprintf(err, errn, "out of memory"); return -1; }
    if (claim_pass(w, nw, binding, NULL, rec, &o, &found, err, errn)) { free(rec); free(o.w); return -1; }
    if (found && out) {
        free(o.w); o = (vec_t){0}; int f2 = 0;
        if (claim_pass(w, nw, binding, rec, NULL, &o, &f2, err, errn)) { free(rec); free(o.w); return -1; }
        *out = o.w; *out_nw = o.n; o.w = NULL;
    }
    free(rec); free(o.w);
    return found;
}

// vka_spv_fout_retype: float colour outputs drawn into integer targets. On Maxwell / Ampere a colour output is a 32-bit register per component and the target's format decides
// how its bits are read: a pixel shader the translator types as float (its outputs computed with float instructions, or moved through float registers) still writes the bits
// it holds into a UINT / SINT target. Vulkan leaves a float output to an integer attachment undefined, and which outputs meet integer attachments is the pipeline's, not
// something the shader's code tells (the library's MOD_UINT / MOD_UINT_MIXED guesses are no longer built or taken). So for a pipeline where a float output meets an integer attachment, the module's
// Output variables at those locations (a float or a float vector) become the unsigned / signed integer type of as many components, each store into one (whole, or a component
// through an access chain) stores the OpBitcast of its value, and each load of one is bit-cast back. The bits reach the target unchanged, as on the Switch.
// Mario Kart World's fragment dcb0504c844f1ecc (DrivePassShaderDefault, paired with task-less mesh programs: by their shape ShadingRateWrite) writes its UINT target 0 this way
enum { SCOutput = 3 };
uint32_t *vka_spv_fout_retype(const uint32_t *w, size_t nw, uint32_t umask, uint32_t smask, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *cls = NULL, *loc = NULL, *ty = NULL; vec_t o = {0};   // cls[id]: 1 uint / 2 int, bit 4 the whole variable (else a component chain); ty: for each float type id its components (1..4), 0 none
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if ((umask | smask) == 0 || (umask & smask)) { snprintf(err, errn, "no output, or an output both uint and int"); return NULL; }
    if (!(cls = calloc(bound, 4)) || !(loc = calloc(bound, 4)) || !(ty = calloc(bound, 4))) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, t_int[2] = {0}, t_ivec[2][5] = {{0}}, p_out_int[2][5] = {{0}};   // [uint/int][components]; the existing types
    uint32_t *ptee = calloc(bound, 4); if (!ptee) FAIL("out of memory");                // Output pointer type → its pointee
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { free(ptee); FAIL("bad instruction at word %zu", i); }
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound) loc[w[i + 1]] = w[i + 3];
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && w[i + 1] < bound) { t_f32 = w[i + 1]; ty[t_f32] = 1; }
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) t_int[w[i + 3] ? 1 : 0] = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 3] >= 2 && w[i + 3] <= 4 && w[i + 1] < bound) {
            if (w[i + 2] == t_f32 && t_f32) ty[w[i + 1]] = w[i + 3];
            for (int c = 0; c < 2; c++) if (w[i + 2] == t_int[c] && t_int[c]) t_ivec[c][w[i + 3]] = w[i + 1];
        }
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCOutput && w[i + 1] < bound) {
            ptee[w[i + 1]] = w[i + 3];
            for (int c = 0; c < 2; c++) { if (w[i + 3] == t_int[c] && t_int[c]) p_out_int[c][1] = w[i + 1]; for (int n = 2; n <= 4; n++) if (w[i + 3] == t_ivec[c][n] && t_ivec[c][n]) p_out_int[c][n] = w[i + 1]; }
        }
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    for (int c = 0; c < 2; c++) t_ivec[c][1] = t_int[c];
    // The output variables to retype: Location in a mask, a pointer to a float or float vector
    uint32_t moved[32], mcomp[32]; int nmoved = 0; uint32_t found = 0, need[2] = {0};   // need[c]: bit n = the integer type of n components (and its pointers) is used
    for (size_t i = 5; i < first_fn;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpVariable && len >= 4 && w[i + 3] == SCOutput && w[i + 1] < bound && w[i + 2] < bound) {
            uint32_t id = w[i + 2], l = loc[id], pt = ptee[w[i + 1]], n = pt < bound ? ty[pt] : 0;
            if (l < 32 && ((umask | smask) >> l & 1)) {
                if (!n) { free(ptee); FAIL("output %u is not a float or float vector", l); }
                if (len > 4) { free(ptee); FAIL("output %u has an initializer", l); }   // (the translator emits none; re-emitted without it, unwritten components would change)
                if (nmoved == 32) { free(ptee); FAIL("too many outputs"); }
                int c = umask >> l & 1 ? 0 : 1;
                cls[id] = (uint32_t)(c + 1) | 16; mcomp[nmoved] = n; moved[nmoved++] = id;
                found |= 1u << l; need[c] |= 1u << n | 2u;   // (the scalar for component chains)
            }
        }
        i += len;
    }
    free(ptee);
    if (found != (umask | smask)) FAIL("outputs %#x are not float Output variables", (umask | smask) & ~found);
    // New ids for the types the module lacks
    uint32_t nb = bound, mk_t[2][5] = {{0}}, mk_p[2][5] = {{0}};
    for (int c = 0; c < 2; c++) for (int n = 1; n <= 4; n++) if (need[c] >> n & 1) {
        if (!t_ivec[c][n]) t_ivec[c][n] = mk_t[c][n] = nb++;
        if (!p_out_int[c][n]) p_out_int[c][n] = mk_p[c][n] = nb++;
    }
    if ((need[0] && !t_ivec[0][1]) || (need[1] && !t_ivec[1][1])) FAIL("no scalar type");
    // Pass 2: copy, retyping (the new types and the moved variables go right before the first function, as in vka_spv_vin_retype)
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            for (int c = 0; c < 2; c++) {
                if (mk_t[c][1]) { uint32_t x[4] = {4u << 16 | OpTypeInt, mk_t[c][1], 32, (uint32_t)c}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                for (int n = 2; n <= 4; n++) if (mk_t[c][n]) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_t[c][n], t_ivec[c][1], (uint32_t)n}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                for (int n = 1; n <= 4; n++) if (mk_p[c][n]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_p[c][n], SCOutput, t_ivec[c][n]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int k = 0; k < nmoved; k++) { uint32_t x[4] = {4u << 16 | OpVariable, p_out_int[(cls[moved[k]] & 3) - 1][mcomp[k]], moved[k], SCOutput}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
        }
        if (op == OpVariable && len >= 4 && w[i + 2] < bound && cls[w[i + 2]] && i < first_fn) { i += len; continue; }   // re-emitted above
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            int c = (cls[w[i + 3]] & 3) - 1; uint32_t r = w[i + 2];
            if (r >= bound) FAIL("bad id");
            if (len != 5 || !(cls[w[i + 3]] & 16)) FAIL("an access chain of %u indexes into a retyped output", len - 4);
            cls[r] = (uint32_t)(c + 1);   // a component: pointer to the integer scalar
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = p_out_int[c][1];
            i += len; continue;
        }
        if (op == OpStore && len >= 3 && w[i + 1] < bound && cls[w[i + 1]]) {
            uint32_t p = w[i + 1], c = (cls[p] & 3) - 1, n = 1;
            if (cls[p] & 16) { for (int k = 0; k < nmoved; k++) if (moved[k] == p) n = mcomp[k]; }
            uint32_t tmp = nb++;
            uint32_t x[4] = {4u << 16 | OpBitcast, t_ivec[c][n], tmp, w[i + 2]}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 2] = tmp;
            i += len; continue;
        }
        if (op == OpLoad && len >= 4 && w[i + 3] < bound && cls[w[i + 3]]) {
            uint32_t p = w[i + 3], c = (cls[p] & 3) - 1, n = 1, ft = w[i + 1], r = w[i + 2], tmp = nb++;
            if (cls[p] & 16) { for (int k = 0; k < nmoved; k++) if (moved[k] == p) n = mcomp[k]; }
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = t_ivec[c][n]; o.w[o.n - len + 2] = tmp;
            uint32_t x[4] = {4u << 16 | OpBitcast, ft, r, tmp}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            i += len; continue;
        }
        if (op != OpName && op != OpMemberName && op != OpEntryPoint && op != OpDecorate && op != OpMemberDecorate && op != OpDecorateId && op != OpDecorateString && op != OpMemberDecorateString
            && i >= first_fn)
            for (uint32_t k = 1; k < len; k++) if (!(op == OpExtInst && k == 4) && w[i + k] < bound && cls[w[i + k]]) FAIL("opcode %u uses a retyped output (id %u)", op, w[i + k]);
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(cls); free(loc); free(ty);
    *out_nw = o.n; return o.w;
fail:
    free(cls); free(loc); free(ty); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_dual_source: dual-source blending. NVN, as Maxwell, takes a pixel shader's output 1 as target 0's second blend source when target 0 blends with a SRC1 factor; the
// translator declares it an ordinary output at Location 1, and Vulkan reads the second source only from Location 0 Index 1. So for such a pipeline, a shader whose colour
// outputs are exactly locations 0 and 1 gets output 1 at Location 0 with Index 1 (the body is unchanged). The library built this module (MOD_DUAL) only for the shaders a
// profile listed (dual_want.tsv), which were never all of them; made here for any shader it applies to, it costs the library nothing (a quarter of Mario Kart World's library
// if built for every such shader)
enum { DecIndex = 32 };
uint32_t *vka_spv_dual_source(const uint32_t *w, size_t nw, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *loc = NULL; uint8_t *out = NULL; vec_t o = {0};
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if (!(loc = calloc(bound, 4)) || !(out = calloc(bound, 1))) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound) loc[w[i + 1]] = w[i + 3];
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecIndex && w[i + 1] < bound && w[i + 3]) FAIL("an output already has Index %u", w[i + 3]);
        else if (op == OpVariable && len >= 4 && w[i + 3] == SCOutput && w[i + 2] < bound && first_fn == nw) out[w[i + 2]] = 1;
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        i += len;
    }
    uint32_t one = 0, seen = 0;   // seen: bit l = an Output variable at Location l (built-ins have none)
    for (uint32_t id = 0; id < bound; id++) if (out[id] && loc[id] != ~0u) {
        if (loc[id] >= 32 || (seen >> loc[id] & 1)) FAIL("output location %u", loc[id]);
        seen |= 1u << loc[id]; if (loc[id] == 1) one = id;
    }
    if (seen != 3) FAIL("colour outputs %#x, not exactly locations 0 and 1", seen);
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!put_n(&o, w + i, len)) FAIL("out of memory");
        if (op == OpDecorate && len >= 4 && w[i + 1] == one && w[i + 2] == DecLocation) {
            o.w[o.n - 1] = 0;
            uint32_t x[4] = {4u << 16 | OpDecorate, one, DecIndex, 1}; if (!put_n(&o, x, 4)) FAIL("out of memory");
        }
        i += len;
    }
    free(loc); free(out);
    *out_nw = o.n; return o.w;
fail:
    free(loc); free(out); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_spec_freeze:Qualcomm's Adreno 840 driver (Vulkan 1.4, driver 2150932524) reads SubgroupLocalInvocationId as 0 in every invocation of a compute or mesh shader
// whose module has a specialization constant (any SpecId, used or not, with or without VkSpecializationInfo), and the subgroup masks derived from it (Eq/Ge/Gt/Le/Lt) as
// those of lane 0; the subgroup operations themselves (shuffle, ballot, scans) still use the real lanes, and pixel shaders are not affected. Such a module with its
// specialization constants made plain constants reads its lanes right: SpecId spec_id takes value (a bool one: nonzero is true), the others keep their defaults, and the SpecId
// decorations are dropped. A malloc'd copy (*out_nw words); NULL when the module reads no lane built-in or has no SpecId (nothing to do), or has a specialization constant
// composite or operation (not folded here)
uint32_t *vka_spv_spec_freeze(const uint32_t *w, size_t nw, uint32_t spec_id, uint32_t value, size_t *out_nw) {
    if (nw < 5 || w[0] != 0x07230203) return NULL;
    enum { MAXSPEC = 16 }; uint32_t sid[MAXSPEC], sval[MAXSPEC]; int ns = 0, lane = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) return NULL;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecSpecId) { if (ns == MAXSPEC) return NULL; sid[ns] = w[i + 1]; sval[ns++] = w[i + 3]; }
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && (w[i + 3] == BISubgroupLocalInvocationId || (w[i + 3] >= BIEq && w[i + 3] <= BILt))) lane = 1;
        else if (op == OpSpecConstantComposite || op == OpSpecConstantOp) return NULL;
        i += len;
    }
    if (!lane || !ns) return NULL;
    uint32_t *o = malloc(nw * 4); if (!o) return NULL;
    size_t n = 0; memcpy(o, w, 5 * 4); n = 5;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecSpecId) { i += len; continue; }
        memcpy(o + n, w + i, len * 4);
        if ((op == OpSpecConstantTrue || op == OpSpecConstantFalse || op == OpSpecConstant) && len >= 3) {
            int k = 0; while (k < ns && sid[k] != w[i + 2]) k++;
            int mine = k < ns && sval[k] == spec_id;
            if (op == OpSpecConstant) { o[n] = len << 16 | OpConstant; if (mine && len == 4) o[n + 3] = value; }
            else o[n] = len << 16 | (mine ? (value ? OpConstantTrue : OpConstantFalse) : op == OpSpecConstantTrue ? OpConstantTrue : OpConstantFalse);
        }
        n += len; i += len;
    }
    *out_nw = n; return o;
}

// vka_spv_img_retype: shader images and textures the translator types as float, bound to textures of an integer format. On Maxwell / Ampere a formatted surface access
// (SULD.P / SUST.P) and a texture fetch move 32-bit registers, and the bound texture's format decides how their bits are read and written: a float typed shader that packs RGB9E5
// or R11G11B10 texels into integer bits and stores them through an R32_UINT texture view writes those bits (Ocarina of Time's agl_ndsr_vr_light compute shader a335c1db6270c355),
// and one that samples an R16G16_UINT, R32_UINT or RGBA8_UINT view gets the integers in its registers. The translator knows an image's format and a texture's class only from
// the shader facts, and without them (no PC pairing) it declares every formatted image a float image of unknown format and every texture a float texture. Vulkan leaves another
// class than the view's undefined, and a float view of the same size in its place (vka_tex.c class_twin) converts: an R16G16 or R8G8B8A8 one as floats or normalized values,
// and even an R32 float view may flush the bits that make a denormal or NaN. So for a pipeline that binds integer textures there, the module's UniformConstant image and
// sampled image variables at set 0 bindings base + n (n in umask / smask) become images of uint / int sampled type, each read, fetch, sample or gather is bit-cast back to
// the float vector the body expects and each texel written is the bit-cast of its float vector: the bits pass unchanged, as on the Switch. Taken: non-arrayed bindings of an
// unknown-format float storage image, a float sampled image or a combined float image and sampler (not a depth image); any other use of them (a depth comparison, a sparse
// read, an atomic through a texel pointer, a copy, a call argument) refuses the module
enum { OpConstantNull = 46, OpTypeImage = 25, OpTypeSampledImage = 27, OpSampledImage = 86, OpImageSampleImplicitLod = 87, OpImageSampleExplicitLod = 88,
       OpImageSampleProjImplicitLod = 91, OpImageSampleProjExplicitLod = 92, OpImageFetch = 95, OpImageGather = 96, OpImageRead = 98, OpImage = 100,
       OpImageQuerySizeLod = 103, OpImageQuerySize = 104, OpImageQueryLod = 105, OpImageQueryLevels = 106, OpImageQuerySamples = 107, SCUniformConstant = 0 };
static int texel_read_op(uint32_t op) {   // a read whose result is the texel vector (operand 3 the image or sampled image)
    return op == OpImageSampleImplicitLod || op == OpImageSampleExplicitLod || op == OpImageSampleProjImplicitLod || op == OpImageSampleProjExplicitLod
        || op == OpImageFetch || op == OpImageGather || op == OpImageRead;
}
uint32_t *vka_spv_img_retype(const uint32_t *w, size_t nw, uint32_t base, uint64_t umask, uint64_t smask, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *cls = NULL, *bind = NULL, *set = NULL, *ty = NULL, *rt = NULL, *ptee = NULL, *si_of = NULL, *limg = NULL; vec_t o = {0};
    // cls[id]: 1 uint / 2 int (bit 4: a retyped variable, else a loaded image; bit 5: a sampled image); ty[id]: components of a float scalar / vector type; rt[id]: an id's
    // result type; si_of[id]: the image type of sampled image type id
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if ((umask | smask) == 0 || (umask & smask)) { snprintf(err, errn, "no image, or an image both uint and int"); return NULL; }
    if (!(cls = calloc(bound, 4)) || !(bind = calloc(bound, 4)) || !(set = calloc(bound, 4)) || !(ty = calloc(bound, 4)) || !(rt = calloc(bound, 4)) || !(ptee = calloc(bound, 4))
        || !(si_of = calloc(bound, 4)) || !(limg = calloc(bound, 4))) FAIL("out of memory");
    for (uint32_t i = 0; i < bound; i++) bind[i] = set[i] = ~0u;
    enum { MAXIMG = 16 };
    struct { uint32_t f[8]; } img[MAXIMG]; uint32_t img_id[MAXIMG]; int nimg = 0;   // every OpTypeImage: its 8 operand words after the result (sampled type .. format)
    uint32_t t_f32 = 0, t_int[2] = {0}, t_ivec[2][5] = {{0}};
    size_t first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpDecorate && len >= 4 && w[i + 1] < bound) { if (w[i + 2] == DecBinding) bind[w[i + 1]] = w[i + 3]; else if (w[i + 2] == DecDescriptorSet) set[w[i + 1]] = w[i + 3]; }
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && w[i + 1] < bound) { t_f32 = w[i + 1]; ty[t_f32] = 1; }
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) t_int[w[i + 3] ? 1 : 0] = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 3] >= 2 && w[i + 3] <= 4 && w[i + 1] < bound) {
            if (w[i + 2] == t_f32 && t_f32) ty[w[i + 1]] = w[i + 3];
            for (int c = 0; c < 2; c++) if (w[i + 2] == t_int[c] && t_int[c]) t_ivec[c][w[i + 3]] = w[i + 1];
        }
        else if (op == OpTypeImage && len >= 9 && w[i + 1] < bound) { if (nimg == MAXIMG) FAIL("more than %d image types", MAXIMG); img_id[nimg] = w[i + 1]; memset(img[nimg].f, 0, 32); memcpy(img[nimg].f, w + i + 2, 7 * 4); nimg++; }
        else if (op == OpTypeSampledImage && len >= 3 && w[i + 1] < bound) si_of[w[i + 1]] = w[i + 2];
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCUniformConstant && w[i + 1] < bound) ptee[w[i + 1]] = w[i + 3];
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        if ((i >= first_fn || op == OpConstant || op == OpConstantComposite || op == OpConstantNull || op == OpUndef) && len >= 3 && w[i + 1] < bound && w[i + 2] < bound
            && op != OpStore && op != OpImageWrite && op != OpDecorate && op != OpName && op != OpFunction) rt[w[i + 2]] = w[i + 1];
        i += len;
    }
    for (int c = 0; c < 2; c++) t_ivec[c][1] = t_int[c];
    // The variables to retype: set 0, binding base + n of a mask, a pointer to a float, non-arrayed, unknown-format storage image (Sampled 2), a float sampled image (Sampled 1)
    // or a sampled image type of one (a combined image and sampler)
    enum { MAXV = 64 };
    uint32_t vid[MAXV], vimg[MAXV]; int nv = 0; uint64_t found = 0;
    for (size_t i = 5; i < first_fn;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpVariable && len >= 4 && w[i + 3] == SCUniformConstant && w[i + 2] < bound && w[i + 1] < bound) {
            uint32_t id = w[i + 2], b = bind[id];
            if (set[id] == 0 && b >= base && b - base < 64 && ((umask | smask) >> (b - base) & 1)) {
                uint32_t pt = ptee[w[i + 1]]; int comb = 0;
                if (pt && pt < bound && si_of[pt]) { pt = si_of[pt]; comb = 1; }
                int k = 0; while (k < nimg && img_id[k] != pt) k++;
                if (k == nimg) FAIL("binding %u is not an image (or an array of them)", b);
                const uint32_t *f = img[k].f;   // sampled type, dim, depth, arrayed, ms, sampled, format
                int storage = f[5] == 2 && f[6] == 0 && !comb, sampled = f[5] == 1 && f[2] != 1;
                if (f[0] != t_f32 || !(storage || sampled)) FAIL("binding %u is not a float storage image of unknown format or a float texture", b);
                if (nv == MAXV) FAIL("too many images");
                int c = umask >> (b - base) & 1 ? 0 : 1;
                cls[id] = (uint32_t)(c + 1) | 16 | (comb ? 32 : 0); vid[nv] = id; vimg[nv++] = (uint32_t)k;
                found |= 1ull << (b - base);
            }
        }
        i += len;
    }
    if (found != (umask | smask)) FAIL("bindings %#llx are not image or texture variables", (unsigned long long)((umask | smask) & ~found));
    // New ids: the integer scalar / vector types the module lacks, an integer twin of each image type taken (or the existing one), its sampled image type (for a texture),
    // and pointers to them
    uint32_t nb = bound, mk_t[2][5] = {{0}}, need[2] = {0};
    for (int k = 0; k < nv; k++) need[(cls[vid[k]] & 3) - 1] = 1;
    for (int c = 0; c < 2; c++) if (need[c]) for (int n = 1; n <= 4; n++) if (!t_ivec[c][n]) t_ivec[c][n] = mk_t[c][n] = nb++;
    uint32_t twin[MAXIMG][2] = {{0}}, mk_twin[MAXIMG][2] = {{0}}, ptwin[MAXIMG][2] = {{0}}, mk_ptwin[MAXIMG][2] = {{0}};
    uint32_t stwin[MAXIMG][2] = {{0}}, mk_stwin[MAXIMG][2] = {{0}}, pstwin[MAXIMG][2] = {{0}}, mk_pstwin[MAXIMG][2] = {{0}};
    for (int k = 0; k < nv; k++) {
        int c = (cls[vid[k]] & 3) - 1, m = (int)vimg[k], comb = (cls[vid[k]] & 32) != 0;
        if (!twin[m][c]) {
            for (int j = 0; j < nimg; j++) if (img[j].f[0] == t_int[c] && t_int[c] && !memcmp(img[j].f + 1, img[m].f + 1, 6 * 4)) twin[m][c] = img_id[j];
            if (!twin[m][c]) twin[m][c] = mk_twin[m][c] = nb++;
            if (img[m].f[5] == 1) {   // a texture: its sampled image type (OpSampledImage of a separate one makes it too)
                for (uint32_t x = 0; x < bound && !mk_twin[m][c] && !stwin[m][c]; x++) if (si_of[x] == twin[m][c]) stwin[m][c] = x;
                if (!stwin[m][c]) stwin[m][c] = mk_stwin[m][c] = nb++;
            }
        }
        uint32_t (*pt)[2] = comb ? pstwin : ptwin, (*mk)[2] = comb ? mk_pstwin : mk_ptwin, pointee = comb ? stwin[m][c] : twin[m][c];
        if (pt[m][c]) continue;
        for (uint32_t p = 0; p < bound && !pt[m][c]; p++) if (ptee[p] == pointee && pointee < bound) pt[m][c] = p;
        if (!pt[m][c]) pt[m][c] = mk[m][c] = nb++;
    }
    // Pass 2: copy, retyping (the new types and the moved variables go right before the first function)
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn) {
            for (int c = 0; c < 2; c++) {
                if (mk_t[c][1]) { uint32_t x[4] = {4u << 16 | OpTypeInt, mk_t[c][1], 32, (uint32_t)c}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                for (int n = 2; n <= 4; n++) if (mk_t[c][n]) { uint32_t x[4] = {4u << 16 | OpTypeVector, mk_t[c][n], t_ivec[c][1], (uint32_t)n}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int m = 0; m < nimg; m++) for (int c = 0; c < 2; c++) {
                if (mk_twin[m][c]) { uint32_t x[9] = {9u << 16 | OpTypeImage, mk_twin[m][c], t_ivec[c][1]}; memcpy(x + 3, img[m].f + 1, 6 * 4); if (!put_n(&o, x, 9)) FAIL("out of memory"); }
                if (mk_stwin[m][c]) { uint32_t x[3] = {3u << 16 | OpTypeSampledImage, mk_stwin[m][c], twin[m][c]}; if (!put_n(&o, x, 3)) FAIL("out of memory"); }
                if (mk_ptwin[m][c]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_ptwin[m][c], SCUniformConstant, twin[m][c]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
                if (mk_pstwin[m][c]) { uint32_t x[4] = {4u << 16 | OpTypePointer, mk_pstwin[m][c], SCUniformConstant, stwin[m][c]}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            }
            for (int k = 0; k < nv; k++) { int c = (cls[vid[k]] & 3) - 1; uint32_t x[4] = {4u << 16 | OpVariable, cls[vid[k]] & 32 ? pstwin[vimg[k]][c] : ptwin[vimg[k]][c], vid[k], SCUniformConstant};
                                           if (!put_n(&o, x, 4)) FAIL("out of memory"); }
        }
        if (op == OpVariable && len >= 4 && w[i + 2] < bound && cls[w[i + 2]] && i < first_fn) { i += len; continue; }   // re-emitted above
        if (op == OpLoad && len >= 4 && w[i + 3] < bound && (cls[w[i + 3]] & 16) && w[i + 2] < bound) {
            uint32_t v = w[i + 3], c = (cls[v] & 3) - 1; int k = 0; while (vid[k] != v) k++;
            cls[w[i + 2]] = (c + 1) | (cls[v] & 32); limg[w[i + 2]] = vimg[k] + 1;
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = cls[v] & 32 ? stwin[vimg[k]][c] : twin[vimg[k]][c];
            i += len; continue;
        }
        if ((op == OpSampledImage || op == OpImage) && len >= 4 && w[i + 3] < bound && cls[w[i + 3]] && w[i + 2] < bound) {   // a texture and a sampler combined, or the image of a combined one
            uint32_t x3 = w[i + 3], c = (cls[x3] & 3) - 1, m = limg[x3] - 1;
            if (!limg[x3] || (op == OpSampledImage) == ((cls[x3] & 32) != 0)) FAIL("opcode %u on a retyped image of the other kind (id %u)", op, x3);
            if (op == OpSampledImage && !stwin[m][c]) FAIL("a storage image combined with a sampler (id %u)", x3);
            cls[w[i + 2]] = (c + 1) | (op == OpSampledImage ? 32 : 0); limg[w[i + 2]] = m + 1;
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = op == OpSampledImage ? stwin[m][c] : twin[m][c];
            i += len; continue;
        }
        if (texel_read_op(op) && len >= 5 && w[i + 3] < bound && cls[w[i + 3]]) {
            uint32_t c = (cls[w[i + 3]] & 3) - 1, ft = w[i + 1], r = w[i + 2], n = ft < bound ? ty[ft] : 0, tmp = nb++;
            if (!n) FAIL("a read of a retyped image into a non-float type %u", ft);
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 1] = t_ivec[c][n]; o.w[o.n - len + 2] = tmp;
            uint32_t x[4] = {4u << 16 | OpBitcast, ft, r, tmp}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            i += len; continue;
        }
        if (op == OpImageWrite && len >= 4 && w[i + 1] < bound && cls[w[i + 1]]) {
            uint32_t c = (cls[w[i + 1]] & 3) - 1, tx = w[i + 3], ft = tx < bound ? rt[tx] : 0, n = ft && ft < bound ? ty[ft] : 0, tmp = nb++;
            if (!n) FAIL("a write of a non-float texel (id %u) into a retyped image", tx);
            uint32_t x[4] = {4u << 16 | OpBitcast, t_ivec[c][n], tmp, tx}; if (!put_n(&o, x, 4)) FAIL("out of memory");
            if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[o.n - len + 3] = tmp;
            i += len; continue;
        }
        int query = op == OpImageQuerySize || op == OpImageQuerySizeLod || op == OpImageQueryLevels || op == OpImageQuerySamples || op == OpImageQueryLod;   // (the image operand only: their results are integers, or the LOD)
        if (!query && op != OpName && op != OpMemberName && op != OpEntryPoint && op != OpDecorate && op != OpMemberDecorate && op != OpDecorateId && op != OpDecorateString
            && op != OpMemberDecorateString && i >= first_fn)
            for (uint32_t k = 1; k < len; k++) if (!(op == OpExtInst && k == 4) && w[i + k] < bound && cls[w[i + k]]) FAIL("opcode %u uses a retyped image (id %u)", op, w[i + k]);
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(cls); free(bind); free(set); free(ty); free(rt); free(ptee); free(si_of); free(limg);
    *out_nw = o.n; return o.w;
fail:
    free(cls); free(bind); free(set); free(ty); free(rt); free(ptee); free(si_of); free(limg); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_instance: an instanced variant of a vertex or pixel shader (vka_draw.c's instanced runs, DM_VK_INSTANCE). Draws that repeat one mesh with only one uniform
// block's offset changed become one instanced draw: every read of the block at `binding` (the translator's vec4 data[4096] constant buffer) goes to data[i + d],
// d (vec4 units) a uint vertex input at location `loc`, fed per instance by the replay, and passed on as a flat uint output at the same location; in the pixel shader a
// flat uint input at `loc`. Checked against a Python reference built on SPIRV-Tools (for Donkey Kong Bananza's 14 most used
// pairs both give the same module byte for byte once reassembled, and spirv-val accepts it), made at pipeline time. Where a read of the block could not be moved (a chain with one index, a load of the whole
// block, the block handed to a function) this refuses the shader instead
enum { OpTypeVoid = 19, OpTypeForwardPointerX = 39, OpFunctionCall = 57, OpIAdd = 128, DecFlat = 14, BIInstanceIndex = 43 };
static int no_result(uint32_t op) {   // function-body instructions without a result type (the rest carry [type, result] in words 1-2)
    return op == OpStore || op == OpBranch || op == OpBranchConditional || op == OpSwitch || op == OpReturn || op == OpReturnValue || op == OpKill || op == OpUnreachable
        || op == OpSelectionMerge || op == OpLoopMerge || op == OpLabel || op == OpCopyMemory || op == OpCopyMemorySized || op == OpImageWrite || op == OpAtomicStore
        || op == OpTerminateInvocation || op == OpFunctionEnd || op == 224 || op == 225 || op == 8 || op == 317 || op == 5380 || op == 218 || op == 219;
}
uint32_t *vka_spv_instance(const uint32_t *w, size_t nw, uint32_t binding, uint32_t loc, size_t *out_nw, char *err, size_t errn) {
#undef FAIL
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t *type_of = NULL; vec_t o = {0};
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    if (!(type_of = calloc(bound, 4))) { snprintf(err, errn, "out of memory"); return NULL; }
    // Pass 1: the stage and entry point, the block's variable, the int types, the places the additions go, the result type of every value an index can be
    int model = -1; uint32_t entry = 0, var = 0, t_u = 0, t_s = 0;
    size_t first_type = 0, first_dec = 0, first_fn = 0, last_gvar = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpEntryPoint && model < 0 && len >= 3) { model = (int)w[i + 1]; entry = w[i + 2]; }
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBinding && w[i + 3] == binding) var = w[i + 1];
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 3] == loc) FAIL("location %u is taken", loc);
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BIInstanceIndex) FAIL("the shader reads its instance index");
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32) { if (w[i + 3] && !t_s) t_s = w[i + 1]; else if (!w[i + 3] && !t_u) t_u = w[i + 1]; }
        if (op == OpDecorate && !first_dec) first_dec = i;
        if (op >= OpTypeVoid && op < OpTypeForwardPointerX && !first_type) first_type = i;
        if (op == OpFunction && !first_fn) first_fn = i;
        if (op == OpVariable && !first_fn) last_gvar = i;
        if ((op == OpConstant || op == OpSpecConstant) && len >= 3 && w[i + 2] < bound) type_of[w[i + 2]] = w[i + 1];
        else if (first_fn && op != OpFunction && !no_result(op) && len >= 3 && w[i + 2] < bound) type_of[w[i + 2]] = w[i + 1];
        i += len;
    }
    if (model != 0 && model != 4) FAIL("only vertex and pixel shaders (execution model %d)", model);
    if (!var) FAIL("no variable at binding %u", binding);
    if (!first_type || !first_dec || !first_fn || !last_gvar) FAIL("no types, decorations, functions or global variables");
    // New ids in the tool's order: uint (when missing), the Input pointer, the input; for a vertex shader the Output pointer and the output
    uint32_t nid = bound, u_new = 0;
    if (!t_u) t_u = u_new = nid++;
    uint32_t p_in = nid++, v_in = nid++, p_out = 0, v_out = 0;
    if (model == 0) { p_out = nid++; v_out = nid++; }
    // Pass 2: the module with the additions; per function the input loaded once (after the entry block's variables) and every chain into the block moved by it
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    int in_fn = 0, need_load = 0; uint32_t fn = 0, ld = 0, ldi = 0, moved = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (i == first_dec) {
            uint32_t d[] = {4u << 16 | OpDecorate, v_in, DecLocation, loc, 3u << 16 | OpDecorate, v_in, DecFlat};
            if (model == 0) { uint32_t dv[] = {4u << 16 | OpDecorate, v_in, DecLocation, loc, 4u << 16 | OpDecorate, v_out, DecLocation, loc, 3u << 16 | OpDecorate, v_out, DecFlat};
                              if (!put_n(&o, dv, 11)) FAIL("out of memory"); }
            else if (!put_n(&o, d, 7)) FAIL("out of memory");
        }
        if (op == OpFunction) { in_fn = 1; fn = w[i + 2]; need_load = 0; if (!put_n(&o, w + i, len)) FAIL("out of memory"); i += len; continue; }
        if (op == OpLabel && in_fn && !need_load && !ld) { need_load = 1; if (!put_n(&o, w + i, len)) FAIL("out of memory"); i += len; continue; }
        if (in_fn && need_load == 1 && op != OpVariable) {   // the entry block's loads, after its variables
            ld = nid++; ldi = t_s ? nid++ : 0;
            uint32_t l[] = {4u << 16 | OpLoad, t_u, ld, v_in}; if (!put_n(&o, l, 4)) FAIL("out of memory");
            if (ldi) { uint32_t b[] = {4u << 16 | OpBitcast, t_s, ldi, ld}; if (!put_n(&o, b, 4)) FAIL("out of memory"); }
            if (v_out && fn == entry) { uint32_t s[] = {3u << 16 | OpStore, v_out, ld}; if (!put_n(&o, s, 3)) FAIL("out of memory"); }
            need_load = 2;
        }
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] == var) {
            if (len < 6) FAIL("a chain into the block with one index");
            uint32_t idx = w[i + 5], it = idx < bound ? type_of[idx] : 0, add = nid++;
            if (it != t_u && !(it == t_s && t_s)) FAIL("an index of a type other than a 32-bit int");
            uint32_t a[] = {5u << 16 | OpIAdd, it, add, idx, it == t_u ? ld : ldi}; if (!put_n(&o, a, 5)) FAIL("out of memory");
            size_t at = o.n; if (!put_n(&o, w + i, len)) FAIL("out of memory");
            o.w[at + 5] = add; moved++; i += len; continue;
        }
        if ((op == OpLoad && len >= 4 && w[i + 3] == var) || (op == OpStore && len >= 3 && w[i + 1] == var) || (op == OpCopyObject && len >= 4 && w[i + 3] == var)
            || ((op == OpPtrAccessChain || op == OpInBoundsPtrAccessChain) && len >= 4 && w[i + 3] == var)) FAIL("the block used other than through chains");
        if (op == OpFunctionCall) for (uint32_t k = 4; k < len; k++) if (w[i + k] == var) FAIL("the block handed to a function");
        if (op == OpFunctionEnd) { in_fn = 0; ld = ldi = 0; }
        if (op == OpEntryPoint) {   // the interface gets the new variables
            size_t at = o.n; if (!put_n(&o, w + i, len) || !put(&o, v_in) || (v_out && !put(&o, v_out))) FAIL("out of memory");
            o.w[at] = (len + 1 + (v_out != 0)) << 16 | OpEntryPoint; i += len; continue;
        }
        if (!put_n(&o, w + i, len)) FAIL("out of memory");
        if (i == first_type) {
            if (u_new) { uint32_t t[] = {4u << 16 | OpTypeInt, u_new, 32, 0}; if (!put_n(&o, t, 4)) FAIL("out of memory"); }
            uint32_t p[] = {4u << 16 | OpTypePointer, p_in, SCInput, t_u}; if (!put_n(&o, p, 4)) FAIL("out of memory");
            if (p_out) { uint32_t q[] = {4u << 16 | OpTypePointer, p_out, SCOutput, t_u}; if (!put_n(&o, q, 4)) FAIL("out of memory"); }
        }
        if (i == last_gvar) {
            uint32_t v[] = {4u << 16 | OpVariable, p_in, v_in, SCInput}; if (!put_n(&o, v, 4)) FAIL("out of memory");
            if (v_out) { uint32_t x[] = {4u << 16 | OpVariable, p_out, v_out, SCOutput}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
        }
        i += len;
    }
    if (!moved) FAIL("no reads of the block");
    o.w[3] = nid;
    free(type_of); *out_nw = o.n; return o.w;
fail:
    free(type_of); free(o.w); return NULL;
#undef FAIL
}

// vka_spv_gs_link: the pixel shader's inputs a geometry shader does not write. A passthrough geometry shader (SPH word 0 bit 24) hands the rasterizer its input primitive
// with every vertex attribute as the vertex shader wrote it; the device has no SPV_NV_geometry_shader_passthrough, so the translator emits the vertices itself
// (EmitterContext gs_passthrough false) and copies the attributes the next stage reads, which it learns only from a linked pixel shader (AttributeUsage.PassthroughAttributes,
// set by TranslatorContext.SetNextStage). The library translates each shader alone, so those copies are missing: DKB's terrain culling geometry shader 5d537f7630ec3671
// writes only gl_Position while the ground's pixel shader 7f7781d3621f0ce6 reads location 19. Turnip links that (the input reads undefined values); Qualcomm's Adreno
// driver (build 718a07726a) refuses the whole pipeline with VK_ERROR_UNKNOWN (-13), so the breakable ground was never drawn. Here, at pipeline time, where the three modules
// are known: each scalar or vector pixel input (32-bit float, int or uint) at a location the geometry shader has no output for gets an output, written before every
// OpEmitVertex from the vertex shader's output at that location for the vertex being emitted (the gl_in index of that vertex's position read, as the translator writes it
// right before; else vertex 0), or a null value when the vertex shader does not write that location either (undefined on the hardware too). *copied / *nulled: the locations.
// NULL with err empty: nothing to add
enum { OpTypeArrayL = 28, OpConstantNullL = 46, OpEmitVertexL = 218, OpEmitStreamVertexL = 220, OpMemberDecorateL = 72, BIPositionL = 0, DecComponentL = 2 };
typedef struct { const uint32_t *w; size_t n; uint32_t bound, *op, *a1, *a2, *a3; } spvmod_t;   // per id declared before the first function: its opcode and operands (smod_open)
static int smod_open(spvmod_t *m, const uint32_t *w, size_t n) {
    memset(m, 0, sizeof *m); m->w = w; m->n = n;
    if (n < 5 || w[0] != 0x07230203) return 0;
    m->bound = w[3];
    if (!(m->op = calloc(m->bound, 4)) || !(m->a1 = calloc(m->bound, 4)) || !(m->a2 = calloc(m->bound, 4)) || !(m->a3 = calloc(m->bound, 4))) return 0;
    for (size_t i = 5; i < n;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > n) return 0;
        if (op == OpFunction) break;
        // a type: its operands after the result; a variable or constant: its type, then the operands after the result (storage class; value)
        uint32_t r = 0, a[3] = {0};
        if (op == OpTypeFloat || op == OpTypeInt || op == OpTypeVector || op == OpTypePointer || op == OpTypeArrayL || op == OpTypeStruct) {
            r = w[i + 1]; for (int k = 0; k < 3; k++) a[k] = 2u + k < len ? w[i + 2 + k] : 0; }
        else if ((op == OpVariable || op == OpConstant) && len >= 4) { r = w[i + 2]; a[0] = w[i + 1]; a[1] = w[i + 3]; a[2] = len > 4 ? w[i + 4] : 0; }
        if (r && r < m->bound) { m->op[r] = op; m->a1[r] = a[0]; m->a2[r] = a[1]; m->a3[r] = a[2]; }
        i += len;
    }
    return 1;
}
static void smod_close(spvmod_t *m) { free(m->op); free(m->a1); free(m->a2); free(m->a3); }
// A type's signature: kind (1 float, 2 int, 3 uint, all 32-bit) << 4 | components; 0 = not a 32-bit scalar or vector
static uint32_t smod_sig(const spvmod_t *m, uint32_t t) {
    if (t >= m->bound) return 0;
    uint32_t n = 1;
    if (m->op[t] == OpTypeVector) { n = m->a2[t]; t = m->a1[t]; if (t >= m->bound || n < 2 || n > 4) return 0; }
    if (m->op[t] == OpTypeFloat && m->a1[t] == 32) return 1u << 4 | n;
    if (m->op[t] == OpTypeInt && m->a1[t] == 32) return (m->a2[t] ? 2u : 3u) << 4 | n;
    return 0;
}
// The user Input or Output variables (sc) by Location: sig[loc] their type's signature (0 none, 0xff a location whose variable has another type or a Component)
static void smod_io(const spvmod_t *m, uint32_t sc, uint8_t sig[32]) {
    memset(sig, 0, 32);
    uint8_t *comp = calloc(m->bound, 1); uint32_t *loc = malloc(m->bound * 4); if (!comp || !loc) { free(comp); free(loc); return; }
    for (uint32_t i = 0; i < m->bound; i++) loc[i] = ~0u;
    for (size_t i = 5; i < m->n;) {
        uint32_t op = m->w[i] & 0xffff, len = m->w[i] >> 16;
        if (op == OpFunction) break;
        if (op == OpDecorate && len >= 4 && m->w[i + 1] < m->bound) { if (m->w[i + 2] == DecLocation) loc[m->w[i + 1]] = m->w[i + 3]; else if (m->w[i + 2] == DecComponentL) comp[m->w[i + 1]] = 1; }
        i += len;
    }
    for (uint32_t v = 0; v < m->bound; v++) {
        if (m->op[v] != OpVariable || m->a2[v] != sc || loc[v] >= 32) continue;
        uint32_t pt = m->a1[v], s = pt < m->bound && m->op[pt] == OpTypePointer ? smod_sig(m, m->a2[pt]) : 0;
        sig[loc[v]] = comp[v] || !s ? 0xff : (uint8_t)s;
    }
    free(comp); free(loc);
}
uint32_t *vka_spv_gs_link(const uint32_t *gw, size_t gn, const uint32_t *vw, size_t vn, const uint32_t *fw, size_t fn, uint32_t *copied, uint32_t *nulled, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    spvmod_t G, Vm, F; vec_t o = {0}, decl = {0}, annot = {0}; uint8_t *isconst = NULL;   // isconst: 2 a Position block, then 1 an integer constant
    *copied = *nulled = 0; err[0] = 0;
    int okg = smod_open(&G, gw, gn), okv = smod_open(&Vm, vw, vn), okf = smod_open(&F, fw, fn);
    if (!okg || !okv || !okf) FAIL("not SPIR-V (%s)", !okg ? "geometry" : !okv ? "vertex" : "pixel");
    uint8_t fin[32], vout[32], gout[32]; smod_io(&F, SCInput, fin); smod_io(&Vm, SCOutput, vout); smod_io(&G, SCOutput, gout);
    uint32_t need = 0;
    for (int l = 0; l < 32; l++) if (fin[l] && fin[l] != 0xff && !gout[l]) need |= 1u << l;
    if (!need) goto none;
    // gl_in: the Input array of a block whose member 0 is BuiltIn Position; its length; constant ids (indexes taken from its access chains)
    uint32_t glin = 0, nvert = 0, ep_at = 0, first_fn = 0, first_annot = 0;
    if (!(isconst = calloc(G.bound, 1))) FAIL("out of memory");   // first: the blocks with a Position member 0 (gl_PerVertex in and out), then the integer constants
    for (size_t i = 5; i < gn;) {
        uint32_t op = gw[i] & 0xffff, len = gw[i] >> 16;
        if (op == OpFunction) { first_fn = (uint32_t)i; break; }
        if (op == OpEntryPoint) ep_at = (uint32_t)i;
        if (is_annot(op) && !first_annot) first_annot = (uint32_t)i;
        if (op == OpMemberDecorateL && len >= 5 && gw[i + 2] == 0 && gw[i + 3] == DecBuiltIn && gw[i + 4] == BIPositionL && gw[i + 1] < G.bound) isconst[gw[i + 1]] = 2;
        i += len;
    }
    if (!first_fn || !ep_at || !first_annot) FAIL("no function, entry point or decoration");
    for (uint32_t v = 0; v < G.bound; v++) {
        if (G.op[v] != OpVariable || G.a2[v] != SCInput) continue;
        uint32_t pt = G.a1[v], at = pt < G.bound ? G.a2[pt] : 0;
        if (at < G.bound && G.op[at] == OpTypeArrayL && G.a1[at] < G.bound && isconst[G.a1[at]] == 2 && G.a2[at] < G.bound && G.op[G.a2[at]] == OpConstant) { glin = v; nvert = G.a2[G.a2[at]]; }
    }
    if (!glin || !nvert || nvert > 6) FAIL("no gl_in array");
    for (uint32_t v = 0; v < G.bound; v++) isconst[v] = G.op[v] == OpConstant && G.a1[v] < G.bound && G.op[G.a1[v]] == OpTypeInt;
    // Types: reused when the module has them (a second declaration of a scalar, vector or pointer type is invalid), else declared before the first function
    uint32_t nb = G.bound;
    #define FIND(cond) ({ uint32_t _r = 0; for (uint32_t _t = 1; _t < G.bound && !_r; _t++) if (cond) _r = _t; _r; })
    uint32_t sc_t[4] = {0}, vec_t_[4][5] = {{0}};
    uint32_t mkp_sc[64], mkp_pt[64], mkp_id[64]; int nmkp = 0;   // pointer types made here
    uint32_t outv[32] = {0}, inv[32] = {0}, pin[32] = {0}, nul[32] = {0}, ty[32] = {0};
    for (int l = 0; l < 32; l++) if (need >> l & 1) {
        uint32_t s = fin[l], k = s >> 4, n = s & 15;
        if (!sc_t[k]) {
            sc_t[k] = k == 1 ? FIND(G.op[_t] == OpTypeFloat && G.a1[_t] == 32) : FIND(G.op[_t] == OpTypeInt && G.a1[_t] == 32 && G.a2[_t] == (k == 2));
            if (!sc_t[k]) { sc_t[k] = nb++; uint32_t x[4] = {(k == 1 ? 3u : 4u) << 16 | (k == 1 ? OpTypeFloat : OpTypeInt), sc_t[k], 32, k == 2}; if (!put_n(&decl, x, k == 1 ? 3 : 4)) FAIL("out of memory"); }
        }
        uint32_t t = sc_t[k];
        if (n > 1) {
            if (!vec_t_[k][n]) { vec_t_[k][n] = FIND(G.op[_t] == OpTypeVector && G.a1[_t] == sc_t[k] && G.a2[_t] == n);
                                 if (!vec_t_[k][n]) { vec_t_[k][n] = nb++; uint32_t x[4] = {4u << 16 | OpTypeVector, vec_t_[k][n], sc_t[k], n}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); } }
            t = vec_t_[k][n];
        }
        ty[l] = t;
        for (int pass = 0; pass < 2; pass++) {   // the Output pointer, then (a copy) the Input pointer to the same type
            uint32_t sc = pass ? SCInput : SCOutput;
            if (pass && vout[l] != s) break;
            uint32_t p = FIND(G.op[_t] == OpTypePointer && G.a1[_t] == sc && G.a2[_t] == t);
            for (int q = 0; q < nmkp && !p; q++) if (mkp_sc[q] == sc && mkp_pt[q] == t) p = mkp_id[q];
            if (!p) { if (nmkp == 64) FAIL("too many types"); p = nb++; mkp_sc[nmkp] = sc; mkp_pt[nmkp] = t; mkp_id[nmkp++] = p; uint32_t x[4] = {4u << 16 | OpTypePointer, p, sc, t}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
            if (!pass) { outv[l] = nb++; uint32_t x[4] = {4u << 16 | OpVariable, p, outv[l], SCOutput}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
            else pin[l] = p;
        }
        uint32_t d[4] = {4u << 16 | OpDecorate, outv[l], DecLocation, (uint32_t)l}; if (!put_n(&annot, d, 4)) FAIL("out of memory");
        if (pin[l]) {   // uint length, the array type, its Input pointer, the variable
            uint32_t u = FIND(G.op[_t] == OpTypeInt && G.a1[_t] == 32 && G.a2[_t] == 0);
            if (!u) { if (!sc_t[3]) { sc_t[3] = nb++; uint32_t x[4] = {4u << 16 | OpTypeInt, sc_t[3], 32, 0}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); } u = sc_t[3]; }
            uint32_t len_c = nb++, arr = nb++, parr = nb++; inv[l] = nb++;
            uint32_t x[] = {4u << 16 | OpConstant, u, len_c, nvert, 4u << 16 | OpTypeArrayL, arr, t, len_c, 4u << 16 | OpTypePointer, parr, SCInput, arr, 4u << 16 | OpVariable, parr, inv[l], SCInput};
            if (!put_n(&decl, x, sizeof x / 4)) FAIL("out of memory");
            uint32_t y[4] = {4u << 16 | OpDecorate, inv[l], DecLocation, (uint32_t)l}; if (!put_n(&annot, y, 4)) FAIL("out of memory");
            *copied |= 1u << l;
        } else { nul[l] = nb++; uint32_t x[3] = {3u << 16 | OpConstantNullL, t, nul[l]}; if (!put_n(&decl, x, 3)) FAIL("out of memory"); *nulled |= 1u << l; }
    }
    #undef FIND
    uint32_t zero = 0;   // vertex 0 when no gl_in read names the vertex: a uint constant
    { uint32_t u = sc_t[3]; if (!u) for (uint32_t t = 1; t < G.bound && !u; t++) if (G.op[t] == OpTypeInt && G.a1[t] == 32 && G.a2[t] == 0) u = t;
      if (!u) { u = sc_t[3] = nb++; uint32_t x[4] = {4u << 16 | OpTypeInt, u, 32, 0}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
      zero = nb++; uint32_t x[4] = {4u << 16 | OpConstant, u, zero, 0}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
    // Copy: annotations before the first one, declarations before the first function, the entry point's interface grown, the copies before each vertex emitted
    if (!put_n(&o, gw, 5)) FAIL("out of memory");
    uint32_t vtx = zero;
    for (size_t i = 5; i < gn;) {
        uint32_t op = gw[i] & 0xffff, len = gw[i] >> 16; const uint32_t *in = gw + i;
        if (i == first_annot && !put_n(&o, annot.w, annot.n)) FAIL("out of memory");
        if (i == first_fn && !put_n(&o, decl.w, decl.n)) FAIL("out of memory");
        if (i == ep_at) {
            size_t at = o.n; if (!put_n(&o, in, len)) FAIL("out of memory");
            for (int l = 0; l < 32; l++) { if (outv[l] && !put(&o, outv[l])) FAIL("out of memory"); if (inv[l] && !put(&o, inv[l])) FAIL("out of memory"); }
            o.w[at] = (uint32_t)(o.n - at) << 16 | OpEntryPoint; i += len; continue;
        }
        if (op == OpFunction) vtx = zero;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 5 && gw[i + 3] == glin && gw[i + 4] < G.bound && isconst[gw[i + 4]]) vtx = gw[i + 4];
        if (op == OpEmitVertexL || op == OpEmitStreamVertexL)
            for (int l = 0; l < 32; l++) {
                if (!outv[l]) continue;
                uint32_t val = nul[l];
                if (inv[l]) { uint32_t p = nb++; val = nb++; uint32_t x[] = {5u << 16 | OpAccessChain, pin[l], p, inv[l], vtx, 4u << 16 | OpLoad, ty[l], val, p}; if (!put_n(&o, x, 9)) FAIL("out of memory"); }
                uint32_t s[3] = {3u << 16 | OpStore, outv[l], val}; if (!put_n(&o, s, 3)) FAIL("out of memory");
            }
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    smod_close(&G); smod_close(&Vm); smod_close(&F); free(decl.w); free(annot.w); free(isconst);
    *out_nw = o.n; return o.w;
none:
fail:
    smod_close(&G); smod_close(&Vm); smod_close(&F); free(decl.w); free(annot.w); free(isconst); free(o.w);
    *copied = *nulled = 0;
    return NULL;
#undef FAIL
}

// vka_spv_gs_fill: a geometry shader that may end without emitting anything is made to emit one degenerate primitive instead (its vertices all at (0, 0, 0, -1), outside
// the clip volume), so every input primitive has the same output count. Adreno renders in tiles: a binning pass runs the vertex and geometry stages to sort the primitives
// into screen tiles, and the rendering pass runs them again. A geometry shader that decides by a float test whether to emit (Donkey Kong Bananza's terrain culling
// shader 5d537f7630ec3671 emits only front-facing, on-screen triangles that cover a pixel) can decide differently in the two passes for a triangle on the edge; with the
// camera inside the ground there are many, and Qualcomm's driver then draws stray triangles and stops the GPU for good (kgsl "possible gpu syncpoint deadlock", a fence never
// reached). The same shader emitting every triangle, or deciding by an exact test, does not; with a degenerate primitive in place of none it does not either (2026-11-08,
// Odin 2 Portal, Adreno 740). Taken: one Geometry entry point, a strip or point output whose OutputVertices holds one primitive, every OpEmitVertex / OpEndPrimitive in the
// entry function (no streams), gl_Position as member 0 of an Output block or a BuiltIn Position Output variable, a vec4 of 32-bit floats. A Private flag cleared at the
// start of the entry function and set after each OpEmitVertex; before each OpReturn of the entry function, when it is still clear, the degenerate primitive is emitted
// (the other outputs as they are: the primitive covers nothing). NULL with err empty: nothing to do (not such a shader); with err: not rewritten
uint32_t *vka_spv_gs_fill(const uint32_t *w, size_t nw, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    enum { ModeOutputVertices = 26, ModeOutputPoints = 27, ModeOutputLineStrip = 28, ModeOutputTriangleStrip = 29, ExecGeometry = 3,
           OpEndPrimitiveF = 219, OpEndStreamPrimitiveF = 221, OpLineF = 8, OpNoLineF = 317 };
    spvmod_t G; vec_t o = {0}, decl = {0}; uint8_t *posblk = NULL;
    err[0] = 0;
    if (!smod_open(&G, w, nw)) FAIL("not SPIR-V");
    uint32_t ep = 0, ep_at = 0, neps = 0, nv = 0, maxv = 0, first_fn = 0, t_bool = 0, posvar_direct = 0;
    if (!(posblk = calloc(G.bound, 1))) FAIL("out of memory");   // 1: a struct whose member 0 is BuiltIn Position; 2: a variable decorated BuiltIn Position
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpFunction) { first_fn = (uint32_t)i; break; }
        if (op == OpEntryPoint && len >= 3) { neps++; if (w[i + 1] == ExecGeometry) { ep = w[i + 2]; ep_at = (uint32_t)i; } }
        if (op == OpExecutionMode && len >= 3 && w[i + 1] == ep) {
            uint32_t m = w[i + 2];
            if (m == ModeOutputVertices && len >= 4) maxv = w[i + 3];
            else if (m == ModeOutputPoints) nv = 1; else if (m == ModeOutputLineStrip) nv = 2; else if (m == ModeOutputTriangleStrip) nv = 3;
        }
        if (op == OpMemberDecorateL && len >= 5 && w[i + 2] == 0 && w[i + 3] == DecBuiltIn && w[i + 4] == BIPositionL && w[i + 1] < G.bound) posblk[w[i + 1]] = 1;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BIPositionL && w[i + 1] < G.bound) posblk[w[i + 1]] = 2;
        if (op == OpTypeBool && len >= 2) t_bool = w[i + 1];
        i += len;
    }
    if (!ep || neps != 1 || !nv || maxv < nv || !first_fn) goto none;
    // The emits: all in the entry function, none to a stream
    uint32_t fn = 0, nemit = 0;
    for (size_t i = first_fn; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction length");
        if (op == OpFunction && len >= 3) fn = w[i + 2];
        if (op == OpEmitStreamVertexL || op == OpEndStreamPrimitiveF) goto none;
        if (op == OpEmitVertexL || op == OpEndPrimitiveF) { if (fn != ep) goto none; nemit += op == OpEmitVertexL; }
        i += len;
    }
    if (!nemit) goto none;
    // gl_Position: an Output variable of a block with member 0 Position (a chain to member 0), or one decorated Position itself
    uint32_t posvar = 0, v4 = 0;
    for (uint32_t v = 1; v < G.bound && !posvar; v++) {
        if (G.op[v] != OpVariable || G.a2[v] != SCOutput || G.a1[v] >= G.bound) continue;
        uint32_t t = G.a2[G.a1[v]];
        if (t < G.bound && G.op[t] == OpTypeStruct && posblk[t] == 1) { posvar = v; v4 = G.a1[t]; }
        else if (posblk[v] == 2) { posvar = v; posvar_direct = 1; v4 = t; }
    }
    if (!posvar || v4 >= G.bound || G.op[v4] != OpTypeVector || G.a2[v4] != 4) goto none;
    uint32_t t_f = G.a1[v4];
    if (t_f >= G.bound || G.op[t_f] != OpTypeFloat || G.a1[t_f] != 32) goto none;
    // Declarations (types reused when the module has them: a second scalar, vector or pointer type of the same kind is invalid), before the first function
    uint32_t nb = G.bound;
    #define FIND(cond) ({ uint32_t _r = 0; for (uint32_t _t = 1; _t < G.bound && !_r; _t++) if (cond) _r = _t; _r; })
    uint32_t t_u = FIND(G.op[_t] == OpTypeInt && G.a1[_t] == 32 && G.a2[_t] == 0);
    if (!t_u) { t_u = nb++; uint32_t x[4] = {4u << 16 | OpTypeInt, t_u, 32, 0}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
    if (!t_bool) { t_bool = nb++; uint32_t x[2] = {2u << 16 | OpTypeBool, t_bool}; if (!put_n(&decl, x, 2)) FAIL("out of memory"); }
    uint32_t p_priv = FIND(G.op[_t] == OpTypePointer && G.a1[_t] == SCPrivate && G.a2[_t] == t_u);
    if (!p_priv) { p_priv = nb++; uint32_t x[4] = {4u << 16 | OpTypePointer, p_priv, SCPrivate, t_u}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); }
    uint32_t p_out = 0;
    if (!posvar_direct) { p_out = FIND(G.op[_t] == OpTypePointer && G.a1[_t] == SCOutput && G.a2[_t] == v4);
                          if (!p_out) { p_out = nb++; uint32_t x[4] = {4u << 16 | OpTypePointer, p_out, SCOutput, v4}; if (!put_n(&decl, x, 4)) FAIL("out of memory"); } }
    #undef FIND
    uint32_t u0 = nb++, u1 = nb++, f0 = nb++, fm1 = nb++, dead = nb++, flag = nb++;
    { uint32_t x[] = {4u << 16 | OpConstant, t_u, u0, 0, 4u << 16 | OpConstant, t_u, u1, 1, 4u << 16 | OpConstant, t_f, f0, 0, 4u << 16 | OpConstant, t_f, fm1, 0xbf800000u,
                      7u << 16 | OpConstantComposite, v4, dead, f0, f0, f0, fm1, 4u << 16 | OpVariable, p_priv, flag, SCPrivate};
      if (!put_n(&decl, x, sizeof x / 4)) FAIL("out of memory"); }
    // Copy: the flag in the entry point's interface from SPIR-V 1.4 (every global there), the declarations before the first function, the entry function rewritten
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    int in_ep = 0, cleared = 0, nret = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_fn && !put_n(&o, decl.w, decl.n)) FAIL("out of memory");
        if (i == ep_at && w[1] >= 0x10400) {
            size_t at = o.n; if (!put_n(&o, in, len) || !put(&o, flag)) FAIL("out of memory");
            o.w[at] = (uint32_t)(o.n - at) << 16 | OpEntryPoint; i += len; continue;
        }
        if (op == OpFunction && len >= 3) { in_ep = w[i + 2] == ep; cleared = 0; }
        if (in_ep && !cleared && op != OpFunction && op != OpFunctionParameter && op != OpLabel && op != OpVariable && op != OpLineF && op != OpNoLineF) {
            uint32_t x[3] = {3u << 16 | OpStore, flag, u0}; if (!put_n(&o, x, 3)) FAIL("out of memory"); cleared = 1;
        }
        if (in_ep && op == OpReturn) {
            uint32_t ld = nb++, z = nb++, fill = nb++, merge = nb++;
            uint32_t x[] = {4u << 16 | OpLoad, t_u, ld, flag, 5u << 16 | OpIEqual, t_bool, z, ld, u0, 3u << 16 | OpSelectionMerge, merge, 0,
                            4u << 16 | OpBranchConditional, z, fill, merge, 2u << 16 | OpLabel, fill};
            if (!put_n(&o, x, sizeof x / 4)) FAIL("out of memory");
            for (uint32_t k = 0; k < nv; k++) {
                uint32_t dst = posvar;
                if (!posvar_direct) { dst = nb++; uint32_t c[5] = {5u << 16 | OpAccessChain, p_out, dst, posvar, u0}; if (!put_n(&o, c, 5)) FAIL("out of memory"); }
                uint32_t st[4] = {3u << 16 | OpStore, dst, dead, 1u << 16 | OpEmitVertexL}; if (!put_n(&o, st, 4)) FAIL("out of memory");
            }
            uint32_t y[] = {1u << 16 | OpEndPrimitiveF, 2u << 16 | OpBranch, merge, 2u << 16 | OpLabel, merge};
            if (!put_n(&o, y, sizeof y / 4)) FAIL("out of memory");
            nret++;
        }
        if (!put_n(&o, in, len)) FAIL("out of memory");
        if (in_ep && op == OpEmitVertexL) { uint32_t x[3] = {3u << 16 | OpStore, flag, u1}; if (!put_n(&o, x, 3)) FAIL("out of memory"); }
        i += len;
    }
    if (!nret) FAIL("no OpReturn in the entry function");
    o.w[3] = nb;
    smod_close(&G); free(decl.w); free(posblk);
    *out_nw = o.n; return o.w;
none:
fail:
    smod_close(&G); free(decl.w); free(posblk); free(o.w);
    return NULL;
#undef FAIL
}

// A pixel shader's colour outputs by location: the components it can write (bit c of comp[loc], loc < 8), for the colour write mask (vka_draw.c). A whole-variable store
// writes all of the variable's components, a chain with a constant index its component, any other use of the variable (a chain with a variable index, a copy, a call) all
// of them; a component the variable does not have (a vec3 output at an RGBA target) is never written. 0 = done; -1 when the module is not read (outputs split by Component
// decorations, not SPIR-V): the caller then masks nothing more than before
int vka_spv_fout_comps(const uint32_t *w, size_t nw, uint8_t comp[8]) {
    enum { DecComponent = 2 };
    memset(comp, 0, 8);
    if (nw < 5 || w[0] != 0x07230203) return -1;
    uint32_t bound = w[3];
    uint32_t *loc = calloc(bound, 4), *ty = calloc(bound, 4), *ptee = calloc(bound, 4), *cval = calloc(bound, 4); uint8_t *isc = calloc(bound, 1), *var = calloc(bound, 1);
    int rc = -1;
    if (!loc || !ty || !ptee || !cval || !isc || !var) goto out;
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, ncomp_of[8] = {0}, var_of[8] = {0};
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) goto out;
        if (op == OpDecorate && len >= 4 && w[i + 1] < bound) { if (w[i + 2] == DecLocation) loc[w[i + 1]] = w[i + 3]; else if (w[i + 2] == DecComponent) goto out; }
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && w[i + 1] < bound) { t_f32 = w[i + 1]; ty[t_f32] = 1; }
        else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32 && w[i + 1] < bound) ty[w[i + 1]] = 1;   // (an integer output: its components count the same)
        else if (op == OpTypeVector && len >= 4 && w[i + 2] < bound && ty[w[i + 2]] && w[i + 1] < bound) ty[w[i + 1]] = w[i + 3];
        else if (op == OpTypePointer && len >= 4 && w[i + 2] == SCOutput && w[i + 1] < bound) ptee[w[i + 1]] = w[i + 3];
        else if (op == OpConstant && len >= 4 && w[i + 2] < bound) { isc[w[i + 2]] = 1; cval[w[i + 2]] = w[i + 3]; }
        else if (op == OpVariable && len >= 4 && w[i + 3] == SCOutput && w[i + 1] < bound && w[i + 2] < bound) {
            uint32_t id = w[i + 2], l = loc[id], pt = ptee[w[i + 1]], n = pt < bound ? ty[pt] : 0;
            if (l < 8 && n >= 1 && n <= 4) { var[id] = 1; var_of[l] = id; ncomp_of[l] = n; if (len > 4) comp[l] = (uint8_t)((1u << n) - 1); }   // (an initializer writes them all)
        }
        i += len;
    }
    (void)t_f32;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op != OpVariable && op != OpDecorate && op != OpName && op != OpEntryPoint && op != OpLoad && op != OpConstant && op > 17) {   // (not the literals of debug, mode and constant instructions)
            int chain = (op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 5;
            for (uint32_t k = 1; k < len; k++) {
                uint32_t id = w[i + k]; if (id >= bound || !var[id]) continue;
                uint32_t l = loc[id], all = (1u << ncomp_of[l]) - 1;
                if (chain && k == 3) { uint32_t x = w[i + 4]; comp[l] |= (uint8_t)(x < bound && isc[x] && cval[x] < ncomp_of[l] ? 1u << cval[x] : all); }
                else comp[l] |= (uint8_t)all;
            }
        }
        i += len;
    }
    (void)var_of;
    rc = 0;
out:
    free(loc); free(ty); free(ptee); free(cval); free(isc); free(var);
    return rc;
}

// vka_spv_pool_fb: texture-use feedback for the texture pool. A shader whose texture handle the translator could not trace to a slot reads the NVN texture pool, the
// update-after-bind sampled-image array at set 1 binding 0 (dmsh_abi_vk.h DMSH_VK_POOL_TEX_BINDING), at the handle's texture ID: agl / gsys lit materials read their
// lightmaps that way, from a handle in a material record in a storage buffer. The host cannot see those IDs (no draw binds them), so it could only make an image for every
// registered texture (DM_VK_EAGER_TEX=1: Ocarina of Time's 6,000 images, issue #97) or for none (the lightmaps read 0: black walls). With this rewrite the GPU says which:
// before each access chain into the pool it loads word id >> 5 of a storage buffer (set `fb_set` binding `fb_binding`, a Block of uint words) and, when bit id & 31 is
// clear, sets it with an atomic OR; vka_tex.c reads the bits back after each submission and makes the images of the IDs read. The same index read again in the same block
// gets no second test. In a loop header block (whose first instructions must stay the header's) the atomic OR is done without the test. The idea and the bitmap's layout
// follow Anka Native's texture-use feedback (MIT, copyright 2026 seedds and 2026 EddizEge: vk_android_spv.py tex_feedback), which rewrites the library's modules at build time; here
// the replay rewrites them at pipeline time, so no library changes. A pixel shader with a store loses its early depth test (its stores must not happen for fragments the
// test would kill): VKA_PFB_EARLY adds EarlyFragmentTests where that gives the same result, which the module decides here (no discard, demote or terminate, no depth, sample
// mask or stencil export, no other memory write; or one discard, the alpha test's under the alpha_spec constant, which the pipeline turns off) except for alpha to coverage
// and the alpha test, which the pipeline decides (vka_tex.c vka_tex_pfb_module gives a pipeline that needs late tests the module without the mode)
enum { PF_BitwiseAnd = 199, PF_ShiftRightLogical = 194, PF_ShiftLeftLogical = 196, PF_AtomicOr = 241, PF_Demote = 5380, PF_EarlyFragmentTests = 9, PF_DepthReplacing = 12,
       PF_BISampleMask = 20, PF_BIFragDepth = 22, PF_BIStencilRef = 5014, PF_Fragment = 4, PF_GLCompute = 5 };
// Word k of an instruction of opcode op (length len) is a literal, not an id, in the instructions a function body has that carry literals among ids (others: none)
static int pf_lit(uint32_t op, uint32_t k) {
    switch (op) {
    case OpExtInst: return k == 4;
    case OpLoad: return k >= 4;
    case OpStore: return k >= 3;
    case 79: return k >= 5;                         // OpVectorShuffle: its components
    case 81: return k >= 4;                         // OpCompositeExtract: its indices
    case 82: return k >= 5;                         // OpCompositeInsert
    case OpSelectionMerge: return k == 2;
    case OpLoopMerge: return k >= 3;
    case OpBranchConditional: return k >= 4;        // branch weights
    case OpSwitch: return k >= 3 && !((k - 3) & 1);
    case 87: case 88: case 91: case 92: case 95: case 98: return k == 5;   // image operands' mask (the operands after it are ids)
    case 89: case 90: case 93: case 94: case 96: case 97: return k == 6;
    default: return 0;
    }
}
static int pf_mem_write(uint32_t op) { return op == OpStore || op == OpCopyMemory || op == OpCopyMemorySized || (op >= 228 && op <= 242) || op == 5614 || op == 5615 || op == 6035; }
static int kd_unsafe(uint32_t op);
static int pf_pass(const uint32_t *w, size_t nw, uint32_t set, uint32_t tex_binding, uint32_t fb_set, uint32_t fb_binding, unsigned flags, uint32_t alpha_spec, const uint32_t *last, uint32_t *rec, vec_t *o,
                   int *sites, int *early, size_t *bounds_ep, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint32_t bound = w[3], nb = bound;
    uint32_t *psc = calloc(bound, 4), *rt = calloc(bound, 4), *dset = malloc(bound * 4), *dbind = malloc(bound * 4), *ity = calloc(bound, 4), *bi = calloc(bound, 4), *vsc = calloc(bound, 4);
    uint8_t *pool = calloc(bound, 1);
    if (!psc || !rt || !dset || !dbind || !ity || !bi || !vsc || !pool) FAIL("out of memory");
    memset(dset, 0xff, bound * 4); memset(dbind, 0xff, bound * 4);
    uint32_t t_u32 = 0, t_bool = 0, p_uni_u32 = 0, model = UINT32_MAX;
    const uint32_t scb = w[1] >= 0x10300 ? SCStorageBuffer : SCUniform, blk = w[1] >= 0x10300 ? 2u : DecBufferBlock;   // (1.3 on: StorageBuffer and Block; before: Uniform and BufferBlock)
    int vtx = 0, kill = 0, mem_writes = 0, has_early = 0, depth_mode = 0, nsites = 0, aspec = 0;
    size_t first_fn = nw, first_annot = nw, last_ep = nw;
    for (size_t i = 5; i < nw;) {   // what the rewrite needs: types, the pool's variables, the sites, and whether a pixel shader's tests can run early
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        // An early depth failure changes helper lanes and subgroup participation.
        // Leave these shaders, member built-ins and multiple entry points alone.
        if (bounds_ep && (kd_unsafe(op) || op == 5381 /* OpIsHelperInvocationEXT */ ||
            (op == OpDecorate && len >= 4 && w[i+2] == DecBuiltIn && w[i+3] == 23 /* HelperInvocation */) ||
            (op == OpMemberDecorate && len >= 5 && w[i+3] == DecBuiltIn) ||
            (op == OpEntryPoint && last_ep != nw))) goto fail;
        if (op == OpEntryPoint && len >= 3) { last_ep = i; if (model == UINT32_MAX) model = w[i + 1]; else if (model != w[i + 1]) FAIL("entry points of two execution models"); if (w[i + 1] >= 1 && w[i + 1] <= 3) vtx = 1; if (w[i + 1] == 0) vtx = 1; }
        else if (op == OpExecutionMode && len >= 3) { if (w[i + 2] == PF_EarlyFragmentTests) has_early = 1; if (w[i + 2] == PF_DepthReplacing || (w[i + 2] >= 14 && w[i + 2] <= 16)) depth_mode = 1; }
        else if (op == OpDecorate && len >= 4 && w[i + 1] < bound) {
            if (w[i + 2] == DecDescriptorSet) dset[w[i + 1]] = w[i + 3];
            else if (w[i + 2] == DecBinding) dbind[w[i + 1]] = w[i + 3];
            else if (w[i + 2] == DecBuiltIn) bi[w[i + 1]] = w[i + 3] + 1;
            else if (w[i + 2] == DecSpecId && w[i + 3] == alpha_spec) aspec = 1;
        }
        else if (op == OpTypeInt && len >= 4 && w[i + 1] < bound) { ity[w[i + 1]] = w[i + 2] | (w[i + 3] ? 0x100u : 0); if (w[i + 2] == 32 && !w[i + 3] && !t_u32) t_u32 = w[i + 1]; }
        else if (op == OpTypeBool && len >= 2 && !t_bool) t_bool = w[i + 1];
        else if ((op == OpTypePointer || op == OpTypeForwardPointer) && len >= 3 && w[i + 1] < bound) {
            psc[w[i + 1]] = w[i + 2] + 1;
            if (op == OpTypePointer && len >= 4 && w[i + 2] == scb && w[i + 3] && w[i + 3] == t_u32 && !p_uni_u32) p_uni_u32 = w[i + 1];
        }
        else if (op == OpVariable && len >= 4 && w[i + 2] < bound) { rt[w[i + 2]] = w[i + 1]; vsc[w[i + 2]] = w[i + 3] + 1; if (dset[w[i + 2]] == set && dbind[w[i + 2]] == tex_binding) pool[w[i + 2]] = 1; }
        else if ((op == OpConstant || op == OpSpecConstant || op == OpConstantNull || op == OpUndef) && len >= 3 && w[i + 2] < bound) rt[w[i + 2]] = w[i + 1];
        if (is_annot(op) && first_annot == nw) first_annot = i;
        if (op == OpFunction && first_fn == nw) first_fn = i;
        if (first_fn < nw) {   // a function's body
            if (op == OpKill || op == OpTerminateInvocation || op == PF_Demote) kill++;
            if (op == OpImageWrite) mem_writes = 1;
            else if (pf_mem_write(op) && len >= 2) { uint32_t p = op == OpStore || op == OpCopyMemory || op == OpCopyMemorySized || op == 228 ? w[i + 1] : len >= 4 ? w[i + 3] : 0;
                uint32_t sc = p < bound && rt[p] < bound && psc[rt[p]] ? psc[rt[p]] - 1 : SCUniform;   // (a pointer of unknown class: counted as memory)
                if (sc_mem(sc)) mem_writes = 1; }
            if (!no_result(op) && op != OpLabel && op != OpFunction && len >= 3 && w[i + 2] < bound) rt[w[i + 2]] = w[i + 1];
            else if (op == OpFunction && len >= 3 && w[i + 2] < bound) rt[w[i + 2]] = w[i + 1];
            int site = (op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && pool[w[i + 3]];
            if (site) {
                if (len != 5) FAIL("a texture pool access chain with %u indices", len - 4);
                uint32_t x = w[i + 4], t = x < bound ? rt[x] : 0;
                if (!t || t >= bound || (ity[t] & 0xff) != 32) FAIL("a texture pool index that is not a 32-bit integer");
                nsites++;
            }
            for (uint32_t k = 1; k < len; k++) if (w[i + k] < bound && pool[w[i + k]] && !(site && k == 3) && !pf_lit(op, k)) FAIL("the texture pool used by opcode %u, not a one-index access chain", op);
        }
        i += len;
    }
    if (!nsites && !bounds_ep) { free(psc); free(rt); free(dset); free(dbind); free(ity); free(bi); free(vsc); free(pool); return 0; }
    if (model == UINT32_MAX || first_fn == nw) FAIL("no entry point or function");
    if (vtx && !(flags & VKA_PFB_VTX_STORES)) FAIL("a vertex-pipeline stage on a device without vertexPipelineStoresAndAtomics");
    int exports = depth_mode;
    for (uint32_t id = 1; id < bound; id++) if (bi[id] && vsc[id] == SCOutput + 1 && (bi[id] - 1 == PF_BIFragDepth || bi[id] - 1 == PF_BISampleMask || bi[id] - 1 == PF_BIStencilRef)) exports = 1;
    if (bounds_ep) {
        if (model == PF_Fragment && !has_early && !exports && !mem_writes && !nsites && kill)
            *bounds_ep = last_ep;
        goto done;
    }
    // Early tests give the result late ones do: kind 1 always, kind 2 when the alpha test is off (its one discard, under the alpha_spec constant, the only one), 0 never
    int kind = model != PF_Fragment || has_early || exports || mem_writes ? 0 : !kill ? 1 : kill == 1 && aspec ? 2 : 0;
    int add_early = (flags & VKA_PFB_EARLY) && kind;
    if (first_annot > first_fn) first_annot = first_fn;
    // New ids, in the same order in both passes: missing types, the buffer's types and variable, the constants; then each site's
    uint32_t mk_u32 = t_u32 ? 0 : nb++, mk_bool = t_bool ? 0 : nb++; if (!t_u32) t_u32 = mk_u32; if (!t_bool) t_bool = mk_bool;
    uint32_t mk_pu = p_uni_u32 && !mk_u32 ? 0 : nb++; if (mk_pu) p_uni_u32 = mk_pu;
    uint32_t rta = nb++, st = nb++, pst = nb++, fbv = nb++, c0 = nb++, c1 = nb++, c5 = nb++, c31 = nb++, cmask = nb++;
    if (!put_n(o, w, 5)) FAIL("out of memory");
    uint32_t cur = 0, cur_orig = 0, done[16]; int ndone = 0, in_fn = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (op == OpEntryPoint && w[1] >= 0x10400) {   // SPIR-V 1.4 on: every global variable the entry point uses is in its interface
            if (!put(o, (len + 1) << 16 | OpEntryPoint) || !put_n(o, in + 1, len - 1) || !put(o, fbv)) FAIL("out of memory");
            if (i == last_ep && add_early) { uint32_t x[] = {3u << 16 | OpExecutionMode, in[2], PF_EarlyFragmentTests}; if (!put_n(o, x, 3)) FAIL("out of memory"); }
            i += len; continue;
        }
        if (i == first_annot) {
            uint32_t x[] = {4u << 16 | OpDecorate, rta, DecArrayStride, 4, 3u << 16 | OpDecorate, st, blk, 5u << 16 | OpMemberDecorate, st, 0, DecOffset, 0,
                            4u << 16 | OpDecorate, fbv, DecDescriptorSet, fb_set, 4u << 16 | OpDecorate, fbv, DecBinding, fb_binding};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
        }
        if (i == first_fn) {
            if (mk_u32) { uint32_t x[] = {4u << 16 | OpTypeInt, mk_u32, 32, 0}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            if (mk_bool) { uint32_t x[] = {2u << 16 | OpTypeBool, mk_bool}; if (!put_n(o, x, 2)) FAIL("out of memory"); }
            if (mk_pu) { uint32_t x[] = {4u << 16 | OpTypePointer, mk_pu, scb, t_u32}; if (!put_n(o, x, 4)) FAIL("out of memory"); }
            uint32_t x[] = {3u << 16 | OpTypeRuntimeArray, rta, t_u32, 3u << 16 | OpTypeStruct, st, rta, 4u << 16 | OpTypePointer, pst, scb, st,
                            4u << 16 | OpVariable, pst, fbv, scb, 4u << 16 | OpConstant, t_u32, c0, 0, 4u << 16 | OpConstant, t_u32, c1, 1,
                            4u << 16 | OpConstant, t_u32, c5, 5, 4u << 16 | OpConstant, t_u32, c31, 31, 4u << 16 | OpConstant, t_u32, cmask, 0xFFFFFu};
            if (!put_n(o, x, sizeof x / 4)) FAIL("out of memory");
        }
        if (op == OpFunction) in_fn = 1;
        else if (op == OpFunctionEnd) in_fn = 0;
        if (op == OpEntryPoint && i == last_ep && add_early) {   // (before 1.4: the mode after the last entry point)
            if (!put_n(o, in, len)) FAIL("out of memory");
            uint32_t x[] = {3u << 16 | OpExecutionMode, in[2], PF_EarlyFragmentTests}; if (!put_n(o, x, 3)) FAIL("out of memory");
            i += len; continue;
        }
        if (op == OpLabel) { cur = cur_orig = in[1]; ndone = 0; if (!put_n(o, in, len)) FAIL("out of memory"); i += len; continue; }
        if (op == OpPhi && last) {   // a parent block that was split ends in its last piece
            if (!put_n(o, in, 3)) FAIL("out of memory");
            for (uint32_t k = 3; k + 1 < len; k += 2) { uint32_t par = in[k + 1]; if (!put(o, in[k]) || !put(o, par < bound && last[par] ? last[par] : par)) FAIL("out of memory"); }
            i += len; continue;
        }
        if (in_fn && (op == OpAccessChain || op == OpInBoundsAccessChain) && len == 5 && in[3] < bound && pool[in[3]]) {
            uint32_t x = in[4]; int seen = 0;
            for (int k = 0; k < ndone; k++) if (done[k] == x) seen = 1;
            if (!seen) {
                if (ndone < 16) done[ndone++] = x;
                (*sites)++;
                int header = 0;
                for (size_t j = i; j < nw;) { uint32_t oj = w[j] & 0xffff; if (oj == OpLoopMerge) header = 1; if (is_term(oj)) break; j += w[j] >> 16; }
                uint32_t iu = x;
                if (rt[x] != t_u32) { iu = nb++; uint32_t y[] = {4u << 16 | OpBitcast, t_u32, iu, x}; if (!put_n(o, y, 4)) FAIL("out of memory"); }
                uint32_t m = nb++, wi = nb++, bt = nb++, bit = nb++, p = nb++;
                uint32_t y[] = {5u << 16 | PF_BitwiseAnd, t_u32, m, iu, cmask, 5u << 16 | PF_ShiftRightLogical, t_u32, wi, m, c5, 5u << 16 | PF_BitwiseAnd, t_u32, bt, m, c31,
                                5u << 16 | PF_ShiftLeftLogical, t_u32, bit, c1, bt, 6u << 16 | OpAccessChain, p_uni_u32, p, fbv, c0, wi};
                if (!put_n(o, y, sizeof y / 4)) FAIL("out of memory");
                if (header) { uint32_t r = nb++, z[] = {7u << 16 | PF_AtomicOr, t_u32, r, p, c1, c0, bit}; if (!put_n(o, z, 7)) FAIL("out of memory"); }   // (scope Device, semantics None)
                else {
                    uint32_t old = nb++, has = nb++, clr = nb++, a = nb++, l = nb++, r = nb++;
                    uint32_t z[] = {4u << 16 | OpLoad, t_u32, old, p, 5u << 16 | PF_BitwiseAnd, t_u32, has, old, bit, 5u << 16 | OpIEqual, t_bool, clr, has, c0,
                                    3u << 16 | OpSelectionMerge, l, 0, 4u << 16 | OpBranchConditional, clr, a, l, 2u << 16 | OpLabel, a,
                                    7u << 16 | PF_AtomicOr, t_u32, r, p, c1, c0, bit, 2u << 16 | OpBranch, l, 2u << 16 | OpLabel, l};
                    if (!put_n(o, z, sizeof z / 4)) FAIL("out of memory");
                    cur = l; if (rec && cur_orig < bound) rec[cur_orig] = l;
                }
            }
        }
        if (!put_n(o, in, len)) FAIL("out of memory");
        i += len;
    }
    (void)cur;
    o->w[3] = nb;
    if (early) *early = add_early ? kind : 0;
done:
    free(psc); free(rt); free(dset); free(dbind); free(ity); free(bi); free(vsc); free(pool);
    return 1;
fail:
    free(psc); free(rt); free(dset); free(dbind); free(ity); free(bi); free(vsc); free(pool);
    return -1;
#undef FAIL
}
// Reuse the pool feedback analysis without injecting any reporting stores.
uint32_t *vka_spv_early_bounds(const uint32_t *w, size_t nw, size_t *out_nw) {
    *out_nw = 0;
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > 0x400000) return NULL;
    size_t ep = nw;
    pf_pass(w, nw, 1, 0, 0, 0, 0, 0, NULL, NULL, NULL, NULL, NULL, &ep, NULL, 0);
    if (ep == nw) return NULL;
    size_t at = ep + (w[ep] >> 16);
    uint32_t *o = malloc((nw + 3) * sizeof *o);
    if (!o) return NULL;
    memcpy(o, w, at * sizeof *o);
    o[at] = (3u << 16) | OpExecutionMode;
    o[at + 1] = w[ep + 2];
    o[at + 2] = PF_EarlyFragmentTests;
    memcpy(o + at + 3, w + at, (nw - at) * sizeof *o);
    *out_nw = nw + 3;
    return o;
}

uint32_t *vka_spv_pool_fb(const uint32_t *w, size_t nw, uint32_t set, uint32_t tex_binding, uint32_t fb_set, uint32_t fb_binding, unsigned flags, uint32_t alpha_spec, size_t *out_nw, int *sites, int *early, char *err, size_t errn) {
    int s0 = 0, e0 = 0; if (!sites) sites = &s0; if (!early) early = &e0;
    *sites = 0; *early = 0; if (errn) err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t *rec = calloc(w[3], 4); vec_t o = {0};
    if (!rec) { snprintf(err, errn, "out of memory"); return NULL; }
    int r = pf_pass(w, nw, set, tex_binding, fb_set, fb_binding, flags, alpha_spec, NULL, rec, &o, sites, early, NULL, err, errn);
    if (r <= 0) { free(rec); free(o.w); *sites = 0; return NULL; }   // (0: no pool read, err empty)
    free(o.w); o = (vec_t){0}; *sites = 0;
    r = pf_pass(w, nw, set, tex_binding, fb_set, fb_binding, flags, alpha_spec, rec, NULL, &o, sites, early, NULL, err, errn);
    free(rec);
    if (r <= 0) { free(o.w); *sites = 0; return NULL; }
    *out_nw = o.n;
    return o.w;
}

// vka_spv_input_remap: a pixel shader drawn behind another stage than the one it was made for. A depth-only prepass whose own mesh modules Qualcomm's driver draws wrong
// is drawn with its colour pass's mesh module instead (vka_draw.c mesh_cut, profile mesh_prepass_cut): that module writes the values the prepass's pixel shader reads at
// other locations, and some not at all. So each user Input variable at location L (L < 16) moves to location (map >> 4L) & 0xf, or, where that nibble is 0xf, becomes a
// Private vec4 holding (0, 0, 0, 1): what Maxwell reads for a generic attribute no earlier stage writes, and what a vertex shader's padded outputs give (vk_android_spv.py
// init_outputs). Its decorations go, and before SPIR-V 1.4 it leaves the entry point's interface; access chains into it are retyped as Private pointers
uint32_t *vka_spv_input_remap(const uint32_t *w, size_t nw, uint64_t map, size_t *out_nw, uint32_t *moved, uint32_t *consts, char *err, size_t errn) {
    *moved = *consts = 0; if (errn) err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3], ver = w[1];
    uint32_t *loc = calloc(bound, 4), *ptr_sc = calloc(bound, 4), *ptr_to = calloc(bound, 4), *var_ty = calloc(bound, 4);
    uint8_t *kind = calloc(bound, 1);   // 1 an Input variable with a location, 2 a built-in, 4 a constant input (or a pointer into one), 8 a moved input
    vec_t o = {0}; char *e = err;
    if (!loc || !ptr_sc || !ptr_to || !var_ty || !kind) { snprintf(e, errn, "out of memory"); goto fail; }
    for (uint32_t i = 0; i < bound; i++) loc[i] = ~0u;
    uint32_t t_f32 = 0, t_v4f = 0;
    for (size_t i = 5; i < nw;) {   // pass 1: types, Input variables, their locations
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { snprintf(e, errn, "bad instruction at word %zu", i); goto fail; }
        if (op == OpDecorate && len >= 4 && w[i + 1] < bound) { if (w[i + 2] == DecLocation) loc[w[i + 1]] = w[i + 3]; else if (w[i + 2] == 11) kind[w[i + 1]] |= 2; }
        else if (op == OpTypeFloat && len >= 3 && w[i + 2] == 32 && !t_f32) t_f32 = w[i + 1];
        else if (op == OpTypeVector && len >= 4 && w[i + 2] == t_f32 && t_f32 && w[i + 3] == 4 && !t_v4f) t_v4f = w[i + 1];
        else if (op == OpTypePointer && len >= 4 && w[i + 1] < bound) { ptr_sc[w[i + 1]] = w[i + 2]; ptr_to[w[i + 1]] = w[i + 3]; }
        else if (op == OpVariable && len >= 4 && w[i + 2] < bound && w[i + 3] == SCInput) var_ty[w[i + 2]] = w[i + 1];
        i += len;
    }
    uint16_t taken = 0;
    for (uint32_t v = 0; v < bound; v++) {
        if (!var_ty[v] || (kind[v] & 2)) continue;
        if (loc[v] >= 16) { snprintf(e, errn, "input %u at location %u (%s)", v, loc[v], loc[v] == ~0u ? "none" : "past 15"); goto fail; }
        uint32_t to = (uint32_t)(map >> (4 * loc[v])) & 0xf;
        if (to == 0xf) {
            if (ptr_to[var_ty[v]] != t_v4f || !t_v4f) { snprintf(e, errn, "input at location %u is not a float vec4", loc[v]); goto fail; }
            kind[v] |= 4; (*consts) |= 1u << loc[v];
        } else {
            if (taken >> to & 1) { snprintf(e, errn, "two inputs moved to location %u", to); goto fail; }
            taken |= (uint16_t)(1u << to);
            if (to != loc[v]) { kind[v] |= 8; (*moved) |= 1u << loc[v]; loc[v] = to; }
        }
    }
    if (!*consts && !*moved) { e[0] = 0; goto fail; }
    // Pass 2: pointers derived from a constant input (access chains into it), and refusals: a pointer to it stored, copied, passed or selected
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 3] < bound && (kind[w[i + 3]] & 4)) {
            if (ptr_sc[w[i + 1]] != SCInput) { snprintf(e, errn, "access chain %u into a constant input with a pointer of another storage class", w[i + 2]); goto fail; }
            kind[w[i + 2]] |= 4;
            continue;
        }
        uint32_t from = op == 62 /*OpStore*/ || op == 63 /*OpCopyMemory*/ ? 1 : op == 57 /*OpFunctionCall*/ ? 4 : op == 83 /*OpCopyObject*/ || op == 67 /*OpPtrAccessChain*/ ? 3
                      : op == 245 /*OpPhi*/ || op == 169 /*OpSelect*/ ? 3 : 0;
        for (uint32_t k = from; from && k < len; k++) if (w[i + k] < bound && (kind[w[i + k]] & 4)) { snprintf(e, errn, "a constant input's pointer used by opcode %u", op); goto fail; }
    }
    // New ids: a Private pointer per pointee a constant input or a chain into one has, the constants 0.0, 1.0 and (0, 0, 0, 1)
    uint32_t nb = bound, priv_of[8][2], npriv = 0;   // [pointee, Private pointer]
    for (uint32_t v = 0; v < bound; v++) {
        if (!(kind[v] & 4)) continue;
        if (!var_ty[v] || (kind[v] & 2)) continue;
        uint32_t pt = ptr_to[var_ty[v]]; int f = 0; for (uint32_t k = 0; k < npriv; k++) f |= priv_of[k][0] == pt;
        if (!f) { if (npriv == 8) { snprintf(e, errn, "too many pointee types"); goto fail; } priv_of[npriv][0] = pt; priv_of[npriv++][1] = nb++; }
    }
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && w[i + 2] < bound && (kind[w[i + 2]] & 4)) {
            uint32_t pt = ptr_to[w[i + 1]]; int f = 0;
            for (uint32_t k = 0; k < npriv; k++) f |= priv_of[k][0] == pt;
            if (!f) { if (npriv == 8) { snprintf(e, errn, "too many pointee types"); goto fail; } priv_of[npriv][0] = pt; priv_of[npriv++][1] = nb++; }
        }
    }
    uint32_t c0 = 0, c1 = 0, cc = 0;
    if (*consts) { c0 = nb++; c1 = nb++; cc = nb++; }
    // Pass 3: the module
    put_n(&o, w, 5); o.w[3] = nb;
    int decl_done = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpEntryPoint && ver < 0x00010400) {
            size_t at = o.n; if (!put(&o, 0)) goto oom;
            uint32_t k = 3; while (k < len && (w[i + k] & 0xff000000u) && (w[i + k] & 0xff) && (w[i + k] >> 8 & 0xff) && (w[i + k] >> 16 & 0xff)) k++;   // the name's words (a word with a zero byte ends it)
            k++; if (k > len) k = len;
            for (uint32_t j = 1; j < k; j++) if (!put(&o, w[i + j])) goto oom;
            for (uint32_t j = k; j < len; j++) if (!(w[i + j] < bound && (kind[w[i + j]] & 4) && var_ty[w[i + j]])) { if (!put(&o, w[i + j])) goto oom; }
            o.w[at] = (uint32_t)(o.n - at) << 16 | OpEntryPoint;
        } else if ((op == OpDecorate || op == OpDecorateId || op == OpDecorateString) && len >= 3 && w[i + 1] < bound && (kind[w[i + 1]] & 4) && var_ty[w[i + 1]]) {
            /* dropped: a Private variable takes no interface decoration */
        } else if (op == OpDecorate && len >= 4 && w[i + 2] == DecLocation && w[i + 1] < bound && (kind[w[i + 1]] & 8)) {
            if (!put_n(&o, w + i, 3) || !put(&o, loc[w[i + 1]])) goto oom;
        } else if (op == OpVariable && len >= 4 && w[i + 2] < bound && (kind[w[i + 2]] & 4) && var_ty[w[i + 2]]) {
            if (!decl_done) {   // the new types and constants, before the first constant input (its pointee types are declared before it)
                for (uint32_t k = 0; k < npriv; k++) { uint32_t x[] = {4u << 16 | OpTypePointer, priv_of[k][1], SCPrivate, priv_of[k][0]}; if (!put_n(&o, x, 4)) goto oom; }
                uint32_t x[] = {4u << 16 | OpConstant, t_f32, c0, 0, 4u << 16 | OpConstant, t_f32, c1, 0x3f800000u, 7u << 16 | OpConstantComposite, t_v4f, cc, c0, c0, c0, c1};
                if (!put_n(&o, x, sizeof x / 4)) goto oom;
                decl_done = 1;
            }
            uint32_t pp = 0; for (uint32_t k = 0; k < npriv; k++) if (priv_of[k][0] == ptr_to[w[i + 1]]) pp = priv_of[k][1];
            uint32_t x[] = {5u << 16 | OpVariable, pp, w[i + 2], SCPrivate, cc};
            if (!put_n(&o, x, 5)) goto oom;
        } else if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && w[i + 2] < bound && (kind[w[i + 2]] & 4)) {
            uint32_t pp = 0; for (uint32_t k = 0; k < npriv; k++) if (priv_of[k][0] == ptr_to[w[i + 1]]) pp = priv_of[k][1];
            if (!put(&o, w[i]) || !put(&o, pp) || !put_n(&o, w + i + 2, len - 2)) goto oom;
        } else if (!put_n(&o, w + i, len)) goto oom;
        i += len;
    }
    free(loc); free(ptr_sc); free(ptr_to); free(var_ty); free(kind);
    *out_nw = o.n;
    return o.w;
oom:
    snprintf(e, errn, "out of memory");
fail:
    free(loc); free(ptr_sc); free(ptr_to); free(var_ty); free(kind); free(o.w);
    return NULL;
}

// vka_spv_no_int64: a module that declares 64-bit integers only to make a physical-storage-buffer pointer from two 32-bit words, for a device without shaderInt64. The translator
// writes such a pointer as %u64 = OpBitcast %ulong %uvec2 (the two words), %p = OpConvertUToPtr %ptr %u64, and declares the Int64 capability for that one type. Qualcomm's
// driver on the Adreno 740 (512.676, Vulkan 1.3.128) has no shaderInt64 and refuses every pipeline of such a module (-13): Kirby and the Forgotten Land - Nintendo Switch 2
// Edition's Star-Crossed World draws, 7,739 modules of its library and 61% of its draws skipped. SPIR-V 1.5 lets OpBitcast make the pointer from the 2-component 32-bit vector
// directly, so the pair becomes %p = OpBitcast %ptr %uvec2, and the 64-bit types, their bitcasts and the capability go. The module moves to SPIR-V 1.5 (from 1.4 on an entry
// point lists every global variable it uses, not only its inputs and outputs: every global variable is added to each entry point's interface; and the BufferBlock decoration
// is gone: a Uniform-class storage buffer becomes a Block in the StorageBuffer class, with every pointer into it). Kirby's 7,739 such modules all come out valid (spirv-val,
// Vulkan 1.3). NULL with *changed 0: nothing to
// do (no Int64, or a 64-bit integer used some other way: the module stays as it is); NULL with err set: a module this does not read
uint32_t *vka_spv_no_int64(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn) {
    enum { OpCapability = 17, CapInt64 = 11, OpConvertUToPtr = 120, OpConstant = 43, OpConstantComposite = 44, SCFunction = 7 };
    *changed = 0; if (err && errn) err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3];
    uint8_t *k = calloc(bound, 1);   // 1: a 64-bit integer type; 2: a bitcast to one from a 2 x 32-bit vector; 4: a 2 x 32-bit integer vector type; 8: a global variable
    uint32_t *vtype = calloc(bound, 4), *bc_from = calloc(bound, 4);   // the result type of a value (bitcast operands); a bitcast's operand
    if (!k || !vtype || !bc_from) { free(k); free(vtype); free(bc_from); snprintf(err, errn, "out of memory"); return NULL; }
    int int64 = 0, ok = 1;
    uint8_t *istype = calloc(bound, 1);
    if (!istype) { free(k); free(vtype); free(bc_from); snprintf(err, errn, "out of memory"); return NULL; }
    for (size_t i = 5; i < nw && ok;) {   // pass 1: the types, 64-bit integers, the bitcasts to them, the global variables
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) { snprintf(err, errn, "truncated"); ok = 0; break; }
        const uint32_t *a = w + i + 1;
        if (op >= 19 && op <= 39 && len >= 2 && a[0] < bound) istype[a[0]] = 1;   // OpTypeVoid … OpTypeForwardPointer
        if (op == OpCapability && a[0] == CapInt64) int64 = 1;
        else if (op == OpTypeInt && len >= 4 && a[0] < bound) { if (a[1] == 64) k[a[0]] |= 1; }
        else if (op == OpTypeVector && len >= 4 && a[0] < bound && a[1] < bound) {
            if (k[a[1]] & 1) ok = 0;   // a vector of 64-bit integers: another use
            else if (a[2] == 2) { size_t j; for (j = 5; j < nw; j += w[j] >> 16) { if (!(w[j] >> 16)) { j = nw; break; } if ((w[j] & 0xffff) == OpTypeInt && w[j + 1] == a[1] && w[j + 2] == 32) break; } if (j < nw) k[a[0]] |= 4; }
        }
        else if (op >= 19 && op <= 39) { for (uint32_t x = 1; x < len - 1; x++) if (a[x] < bound && (k[a[x]] & 1)) ok = 0; }   // a struct, pointer, array or function type of one: another use
        else if (op == OpVariable && len >= 4 && a[1] < bound && a[2] != SCFunction) k[a[1]] |= 8;
        else if (op == OpBitcast && len == 4 && a[0] < bound && a[1] < bound && a[2] < bound && (k[a[0]] & 1)) { k[a[1]] |= 2; bc_from[a[1]] = a[2]; }
        if (len >= 3 && a[0] < bound && istype[a[0]] && a[1] < bound) vtype[a[1]] = a[0];   // an instruction with a result type
        i += len;
    }
    for (size_t i = 5; i < nw && ok;) {   // pass 2: any other use of a 64-bit type or of such a bitcast's result
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *a = w + i + 1;
        int skip = op == OpName || op == OpDecorate || op == OpMemberDecorate || op == OpEntryPoint || (op >= 19 && op <= 39) || op == OpCapability
                   || (op == OpBitcast && len == 4 && a[1] < bound && (k[a[1]] & 2)) || (op == OpConvertUToPtr && len == 4 && a[2] < bound && (k[a[2]] & 2));
        // (the literal words of the common instructions are not ids: a constant's value, memory operands, indices and the like)
        uint32_t ids = len - 1;
        switch (op) {
        case 3: case 6: case 7: case 8: case 10: case 11: case 14: case 16: case 246: case 247: ids = 0; break;   // Source, MemberName, String, Line, Extension, ExtInstImport, MemoryModel, ExecutionMode, merges
        case OpConstant: case 50: ids = 2; break;   // (Spec)Constant: the type and the result
        case 61: ids = ids < 3 ? ids : 3; break;   // Load: type, result, pointer
        case 82: ids = ids < 4 ? ids : 4; break;   // CompositeInsert: type, result, object, composite
        case 62: ids = ids < 2 ? ids : 2; break;   // Store: pointer, object
        case 81: ids = ids < 3 ? ids : 3; break;   // CompositeExtract: type, result, composite
        case 79: ids = ids < 4 ? ids : 4; break;   // VectorShuffle: type, result, the two vectors
        case 251: ids = ids < 1 ? ids : 1; break;   // Switch: the selector (then literals and labels)
        }
        if (!skip) for (uint32_t x = 0; x < ids; x++) if (a[x] < bound && (k[a[x]] & 3) && !(op == 12 && x == 3)) { ok = 0; break; }   // (ExtInst: its 4th word is the instruction number)
        i += len;
    }
    free(istype);    for (uint32_t x = 0; x < bound && ok; x++) if ((k[x] & 2) && !(bc_from[x] < bound && (k[vtype[bc_from[x]]] & 4))) ok = 0;   // a bitcast from something other than 2 x 32-bit
    if (!int64 || !ok) { free(k); free(vtype); free(bc_from); return NULL; }
    // SPIR-V 1.4 drops the BufferBlock decoration that the translator's storage buffers carry (a Uniform-class block): each becomes Block, its variables and every pointer
    // into them StorageBuffer-class (a StorageBuffer pointer type to the same pointee: the module's own, or a new one declared after the Uniform one)
    enum { OpTypeArray = 28, OpTypeRuntimeArray = 29, OpTypePointer = 32, OpFunctionParameter = 55, OpFunctionCall = 57, OpAccessChain = 65, OpInBoundsAccessChain = 66,
           OpPtrAccessChain = 67, OpInBoundsPtrAccessChain = 70, OpCopyObject = 83, OpSelect = 169, OpPhi = 245, DecBufferBlock = 3, DecBlock = 2, SCUniform = 2, SCStorageBuffer = 12 };
    uint8_t *sb = calloc(bound, 1);   // 1: a BufferBlock struct or an array of one; 2: a pointer into a storage buffer; 4: a Uniform pointer type such a pointer has
    uint32_t *pt_sc = calloc(bound, 4), *pt_to = calloc(bound, 4), *sbty = calloc(bound, 4), nbound = bound;   // a pointer type's class and pointee; its StorageBuffer twin
    if (!sb || !pt_sc || !pt_to || !sbty) { free(sb); free(pt_sc); free(pt_to); free(sbty); free(k); free(vtype); free(bc_from); snprintf(err, errn, "out of memory"); return NULL; }
    for (size_t i = 5; i < nw && ok; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *a = w + i + 1;
        if (op == OpDecorate && len >= 3 && a[1] == DecBufferBlock && a[0] < bound) sb[a[0]] |= 1;
        else if ((op == OpTypeArray || op == OpTypeRuntimeArray) && len >= 3 && a[0] < bound && a[1] < bound && (sb[a[1]] & 1)) sb[a[0]] |= 1;
        else if (op == OpTypePointer && len == 4 && a[0] < bound) { pt_sc[a[0]] = a[1]; pt_to[a[0]] = a[2]; }
        else if (op == OpVariable && len >= 4 && a[0] < bound && a[1] < bound && a[2] == SCUniform && pt_to[a[0]] < bound && (sb[pt_to[a[0]]] & 1)) { sb[a[1]] |= 2; sb[a[0]] |= 4; }
        else if ((op == OpAccessChain || op == OpInBoundsAccessChain || op == OpPtrAccessChain || op == OpInBoundsPtrAccessChain || op == OpCopyObject) && len >= 4 && a[0] < bound
                 && a[1] < bound && a[2] < bound && (sb[a[2]] & 2)) { if (pt_sc[a[0]] != SCUniform) ok = 0; sb[a[1]] |= 2; sb[a[0]] |= 4; }
        else if (op == OpFunctionParameter && len >= 3 && a[0] < bound && pt_sc[a[0]] == SCUniform) ok = 0;   // (a pointer passed to a function: not rewritten)
        else if ((op == OpPhi || op == OpSelect || op == OpFunctionCall) && len >= 3) { for (uint32_t x = 2; x < len - 1; x++) if (a[x] < bound && (sb[a[x]] & 2)) ok = 0; }
    }
    for (uint32_t t = 0; t < bound && ok; t++) {   // each Uniform pointer type a storage-buffer pointer has: its StorageBuffer twin
        if (!(sb[t] & 4)) continue;
        for (uint32_t u = 0; u < bound && !sbty[t]; u++) if (pt_sc[u] == SCStorageBuffer && pt_to[u] == pt_to[t]) sbty[t] = u;
        if (!sbty[t]) sbty[t] = nbound++;
    }
    if (!ok) { snprintf(err, errn, "a storage-buffer pointer passed to a function, selected or merged"); free(sb); free(pt_sc); free(pt_to); free(sbty); free(k); free(vtype); free(bc_from); return NULL; }
    vec_t o = {0};
    int good = put_n(&o, w, 5);
    if (good && o.w[1] < 0x10500) o.w[1] = 0x10500;
    if (good) o.w[3] = nbound;
    for (size_t i = 5; i < nw && good;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *a = w + i + 1;
        if (op == OpDecorate && len >= 3 && a[1] == DecBufferBlock) { good = put_n(&o, w + i, len); if (good) o.w[o.n - len + 2] = DecBlock; i += len; continue; }
        if (op == OpTypePointer && len == 4 && a[0] < bound && (sb[a[0]] & 4) && sbty[a[0]] >= bound) {   // a new StorageBuffer twin after the Uniform type
            good = put_n(&o, w + i, len) && put(&o, 4u << 16 | OpTypePointer) && put(&o, sbty[a[0]]) && put(&o, SCStorageBuffer) && put(&o, a[2]); i += len; continue; }
        if (op == OpVariable && len >= 4 && a[1] < bound && (sb[a[1]] & 2)) { good = put_n(&o, w + i, len); if (good) { o.w[o.n - len + 1] = sbty[a[0]]; o.w[o.n - len + 3] = SCStorageBuffer; } i += len; continue; }
        if ((op == OpAccessChain || op == OpInBoundsAccessChain || op == OpPtrAccessChain || op == OpInBoundsPtrAccessChain || op == OpCopyObject) && len >= 4 && a[1] < bound && (sb[a[1]] & 2)) {
            good = put_n(&o, w + i, len); if (good) o.w[o.n - len + 1] = sbty[a[0]]; i += len; continue; }
        if (op == OpCapability && a[0] == CapInt64) { i += len; continue; }
        if ((op == OpTypeInt && (k[a[0]] & 1)) || (op == OpBitcast && len == 4 && (k[a[1]] & 2))) { i += len; continue; }
        if ((op == OpName || op == OpDecorate) && len >= 2 && a[0] < bound && (k[a[0]] & 3)) { i += len; continue; }
        if (op == OpConvertUToPtr && len == 4 && (k[a[2]] & 2)) { good = put(&o, 4u << 16 | OpBitcast) && put(&o, a[0]) && put(&o, a[1]) && put(&o, bc_from[a[2]]); i += len; continue; }
        if (op == OpEntryPoint && len >= 4) {
            uint32_t s = 2; while (s < len - 1 && (a[s] >> 24)) s++; s++;   // past the name's last word (its last byte is 0)
            size_t at = o.n; good = put_n(&o, w + i, len);
            for (uint32_t g = 0; g < bound && good; g++) {
                if (!(k[g] & 8)) continue;
                int listed = 0; for (uint32_t x = s; x < len - 1; x++) if (a[x] == g) listed = 1;
                if (!listed) good = put(&o, g);
            }
            if (good) o.w[at] = (uint32_t)(o.n - at) << 16 | OpEntryPoint;
            i += len; continue;
        }
        good = put_n(&o, w + i, len); i += len;
    }
    free(k); free(vtype); free(bc_from); free(sb); free(pt_sc); free(pt_to); free(sbty);
    if (!good) { free(o.w); snprintf(err, errn, "out of memory"); return NULL; }
    *changed = 1; *out_nw = o.n; return o.w;
}
// NVN's indexed texture handles can differ across lanes. Mark the resource operands, including an OpImage or a sampled image
// made from them, so the Vulkan compiler keeps that distinction. Constant and provably uniform indices need no decoration.
uint32_t *vka_spv_sampled_nonuniform(const uint32_t *w, size_t nw, uint64_t binding_bits, size_t *out_nw) {
    enum { OpExtension = 10, OpCapability = 17, CapShaderNonUniform = 5301, CapSampledNonUniform = 5307, DecNonUniform = 5300 };
    enum { Set0 = 1, Binding = 2, Constant = 4, Array = 8, Varying = 16, Decorated = 32, UniformPtr = 64, UniformValue = 128, UniformBlock = 256 };
    enum { SCUniform = 2, SCPushConstant = 9, DecBlock = 2, OpCompositeExtract = 81,
           OpIAdd = 128, OpISub = 130, OpIMul = 132, OpShiftRightLogical = 194, OpBitwiseAnd = 199 };
    *out_nw = 0;
    if (!binding_bits || nw < 5 || w[0] != 0x07230203 || w[3] > nw * 4) return NULL;
    uint32_t bound = w[3];
    uint16_t *ids = calloc(bound, sizeof *ids);
    if (!ids) return NULL;
    vec_t out = {0};
    size_t after_caps = 5, first_annotation = nw;
    int shader_cap = 0, sampled_cap = 0, extension = 0, changed = 0;
    const char ext[] = "SPV_EXT_descriptor_indexing";
    for (size_t i = 5; i < nw;) {
        unsigned op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || len > nw - i) goto done;
        const uint32_t *x = w + i;
        if (op == OpCapability && len == 2) {
            after_caps = i + len;
            shader_cap |= x[1] == CapShaderNonUniform;
            sampled_cap |= x[1] == CapSampledNonUniform;
        } else if (op == OpExtension && (len - 1) * 4 >= sizeof ext && !memcmp(x + 1, ext, sizeof ext)) {
            extension = 1;
        } else if (op == OpDecorate || op == OpMemberDecorate) {
            if (first_annotation == nw) first_annotation = i;
            if (op == OpDecorate && len >= 3 && x[1] < bound) {
                if (x[2] == DecNonUniform) ids[x[1]] |= Decorated;
                if (x[2] == DecBlock) ids[x[1]] |= UniformBlock;
                if (len == 4 && x[2] == DecDescriptorSet && x[3] == 0) ids[x[1]] |= Set0;
                if (len == 4 && x[2] == DecBinding && x[3] < 64 && (binding_bits >> x[3] & 1)) ids[x[1]] |= Binding;
            }
        } else if ((op == OpConstant || op == OpConstantNull || op == OpSpecConstant) && len >= 3 && x[2] < bound) {
            ids[x[2]] |= Constant;
        } else if (op == OpTypePointer && len == 4 && x[1] < bound && x[3] < bound) {
            // Uniform with BufferBlock is legacy storage-buffer syntax and can be written.
            if (x[2] == SCUniform && (ids[x[3]] & UniformBlock)) ids[x[1]] |= UniformPtr;
        } else if (op == OpVariable && len >= 4 && x[2] < bound) {
            if (x[3] == SCPushConstant || (x[3] == SCUniform && x[1] < bound && (ids[x[1]] & UniformPtr))) ids[x[2]] |= UniformPtr;
            if (x[3] == 0 && (ids[x[2]] & (Set0 | Binding)) == (Set0 | Binding)) ids[x[2]] |= Array;
        } else if (len >= 4 && x[2] < bound && x[3] < bound) {
            if (op == OpAccessChain || op == OpInBoundsAccessChain) {
                if (len == 5 && (ids[x[3]] & Array) && x[4] < bound && !(ids[x[4]] & (Constant | UniformValue)))
                    ids[x[2]] |= Varying;
                if (ids[x[3]] & UniformPtr) {
                    unsigned index = 4;
                    while (index < len && x[index] < bound && (ids[x[index]] & (Constant | UniformValue))) index++;
                    if (index == len) ids[x[2]] |= UniformPtr;
                }
            } else if ((op == OpLoad || op == OpImage || op == OpCopyObject || op == OpSampledImage) &&
                     ((ids[x[3]] & Varying) || (op == OpSampledImage && len == 5 && x[4] < bound && (ids[x[4]] & Varying)))) ids[x[2]] |= Varying;
            if (op == OpLoad && (ids[x[3]] & UniformPtr)) ids[x[2]] |= UniformValue;
            if (op == OpCopyObject) ids[x[2]] |= ids[x[3]] & (Constant | UniformPtr | UniformValue);
            if ((op == OpBitcast || op == OpCompositeExtract) && (ids[x[3]] & (Constant | UniformValue))) ids[x[2]] |= UniformValue;
            if (len == 5 && (op == OpIAdd || op == OpISub || op == OpIMul ||
                             (op >= OpShiftRightLogical && op <= OpBitwiseAnd)) &&
                x[4] < bound && (ids[x[3]] & (Constant | UniformValue)) && (ids[x[4]] & (Constant | UniformValue)))
                ids[x[2]] |= UniformValue;
            if ((ids[x[2]] & (Varying | Decorated)) == Varying) changed = 1;
        }
        i += len;
    }
    if (!changed || first_annotation == nw || !put_n(&out, w, after_caps)) goto done;
    if (!shader_cap && (!put(&out, 2u << 16 | OpCapability) || !put(&out, CapShaderNonUniform))) goto done;
    if (!sampled_cap && (!put(&out, 2u << 16 | OpCapability) || !put(&out, CapSampledNonUniform))) goto done;
    if (!extension && w[1] < 0x00010500) {
        uint32_t x[1 + (sizeof ext + 3) / 4] = {0};
        x[0] = (uint32_t)(sizeof x / 4) << 16 | OpExtension;
        memcpy(x + 1, ext, sizeof ext);
        if (!put_n(&out, x, sizeof x / 4)) goto done;
    }
    if (!put_n(&out, w + after_caps, first_annotation - after_caps)) goto done;
    for (uint32_t id = 1; id < bound; ++id) if ((ids[id] & (Varying | Decorated)) == Varying) {
        uint32_t x[] = {3u << 16 | OpDecorate, id, DecNonUniform};
        if (!put_n(&out, x, 3)) goto done;
    }
    if (!put_n(&out, w + first_annotation, nw - first_annotation)) goto done;
    *out_nw = out.n;
done:
    free(ids);
    if (!*out_nw) { free(out.w); return NULL; }
    return out.w;
}

int vka_spv_discards(const uint32_t *w, size_t nw) {
    if (nw < 5 || w[0] != 0x07230203) return 0;
    for (size_t i = 5; i < nw;) { uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (!len) return 0; if (op == OpKill || op == OpTerminateInvocation || op == PF_Demote) return 1; i += len; }
    return 0;
}
int vka_spv_declares_int64(const uint32_t *w, size_t nw) {   // 1 = OpCapability Int64
    if (nw < 5 || w[0] != 0x07230203) return 0;
    for (size_t i = 5; i < nw;) { uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (!len) return 0; if (op == 17 && len >= 2 && w[i + 1] == 11) return 1; if (op == 54) return 0; i += len; }   // (capabilities come first; stops at the first function)
    return 0;
}

// Some older Adreno drivers interpolate inputs incorrectly in a depth-only pass.
// Mirror each direct FragDepth store to a private R8 attachment. Keep the original
// value, control flow and depth store. Only accept one fragment entry and no other output.
uint32_t *vka_spv_depth_color(const uint32_t *w, size_t nw, size_t *out_count) {
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] >= 0x3fffff) return NULL;
    uint32_t depth = 0, ptr = 0, color = w[3];
    size_t entry = 0, decor = 0, var = 0, stores = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || len > nw - i) return NULL;
        if (op == OpEntryPoint) {
            if (entry || len < 5 || len == 0xffff || w[i+1] != PF_Fragment) return NULL;
            entry = i;
        }
        if (op == OpDecorate && len == 4 && w[i+2] == DecBuiltIn && w[i+3] == PF_BIFragDepth) {
            decor = i;
            depth = w[i+1];
        }
        if (op == OpVariable && len >= 4 && w[i+3] == SCOutput) {
            if (!depth || var || w[i+2] != depth) return NULL;
            var = i;
            ptr = w[i+1];
        }
        if (op == OpStore && len >= 3 && w[i+1] == depth) stores++;
        i += len;
    }
    if (!entry || !ptr || !stores || nw > SIZE_MAX / 4 / 3) return NULL;
    uint32_t *out = malloc((nw + 9 + 3 * stores) * sizeof *out);
    if (!out) return NULL;
    memcpy(out, w, 5 * sizeof *w);
    out[3]++;
    size_t pos = 5;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (i == decor) {
            out[pos++] = (4u << 16) | OpDecorate; out[pos++] = color; out[pos++] = DecLocation; out[pos++] = 0;
        }
        if (i == var) {
            out[pos++] = (4u << 16) | OpVariable; out[pos++] = ptr; out[pos++] = color; out[pos++] = SCOutput;
        }
        if (op == OpStore && len >= 3 && w[i+1] == depth) {
            out[pos++] = (3u << 16) | OpStore; out[pos++] = color; out[pos++] = w[i+2];
        }
        memcpy(out + pos, w + i, len * sizeof *w);
        if (i == entry) out[pos] += 1u << 16;
        pos += len;
        if (i == entry) out[pos++] = color;
        i += len;
    }
    *out_count = pos;
    return out;
}

// Keep rounding of the FragDepth value when
// a later EQUAL pass may compare this depth with a value calculated by a different shader.
// Preserve the guest's separate arithmetic instructions as well as its explicit fused multiply-add. Follow the
// scalar SSA expression feeding a direct FragDepth store. Sampling coordinates and unrelated colour math stay fast.
uint32_t *vka_spv_precise_depth(const uint32_t *w, size_t nw, size_t *out_count) {
    enum { ExtInstImport = 11, FNegate = 127, FAdd = 129, FSub = 131, FMul = 133, FDiv = 136,
           GLSLstd450Fma = 50, NoContraction = 42 };
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > 0x3fffff) return NULL;
    uint32_t bound = w[3], glsl = 0, depth = 0;
    size_t insert = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || len > nw - i) return NULL;
        if (op == OpFunction) break;
        if (op == ExtInstImport && len == 6 && !memcmp(w + i + 2, "GLSL.std.450", 13)) glsl = w[i+1];
        if (op == OpDecorate && len == 4 && w[i+2] == DecBuiltIn && w[i+3] == PF_BIFragDepth) {
            insert = i;
            depth = w[i+1];
        }
        i += len;
    }
    if (!depth || depth >= bound) return NULL;
    struct expr { size_t offset; unsigned char first, stride, arithmetic, precise, seen; };
    struct expr *expr = calloc(bound, sizeof *expr);
    uint32_t *queue = malloc((size_t)bound * sizeof *queue), *out = NULL;
    size_t size = 0, additions = 0;
    if (!expr || !queue) goto done;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || len > nw - i) goto done;
        if (op == OpDecorate && len == 3 && w[i+2] == NoContraction && w[i+1] < bound)
            expr[w[i+1]].precise = 1;
        if (op == OpStore && len >= 3 && w[i+1] == depth && w[i+2] < bound && !expr[w[i+2]].seen) {
            expr[w[i+2]].seen = 1;
            queue[size++] = w[i+2];
        }
        unsigned first = 0, stride = 1, arithmetic = 0;
        if ((op == FAdd || op == FSub || op == FMul || op == FDiv) && len == 5) {
            first = 3; arithmetic = 1;
        } else if (op == OpExtInst && len == 8 && glsl && w[i+3] == glsl && w[i+4] == GLSLstd450Fma) {
            first = 5; arithmetic = 1;
        } else if ((op == FNegate || op == OpCopyObject) && len == 4) first = 3;
        else if (op == OpSelect && len == 6) first = 4;
        else if (op == OpPhi && len >= 5) { first = 3; stride = 2; }
        if (first && w[i+2] < bound) {
            struct expr *e = &expr[w[i+2]];
            e->offset = i; e->first = first; e->stride = stride; e->arithmetic = arithmetic;
        }
        i += len;
    }
    for (size_t q = 0; q < size; q++) {
        const struct expr *e = &expr[queue[q]];
        if (!e->first) continue;
        if (e->arithmetic && !e->precise) additions++;
        unsigned len = w[e->offset] >> 16;
        for (unsigned j = e->first; j < len; j += e->stride) {
            uint32_t id = w[e->offset+j];
            if (id >= bound || expr[id].seen) continue;
            expr[id].seen = 1;
            queue[size++] = id;
        }
    }
    if (!additions || nw > SIZE_MAX / sizeof *out - 3 * additions) goto done;
    out = malloc((nw + 3 * additions) * sizeof *out);
    if (!out) goto done;
    memcpy(out, w, insert * sizeof *out);
    size_t pos = insert;
    for (size_t q = 0; q < size; q++) {
        uint32_t id = queue[q];
        if (expr[id].arithmetic && !expr[id].precise) {
            out[pos++] = (3u << 16) | OpDecorate; out[pos++] = id; out[pos++] = NoContraction;
        }
    }
    memcpy(out + pos, w + insert, (nw - insert) * sizeof *out);
    *out_count = nw + 3 * additions;
done:
    free(expr); free(queue);
    return out;
}

int vka_spv_only_shuffles(const uint32_t *w, size_t nw) {
    if (nw < 5 || w[0] != 0x07230203 || vka_spv_subgroup_rows(w, nw)) return 0;
    int n = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) return 0;
        if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] != BISubgroupLocalInvocationId && bi_kind(w[i + 3])) return 0;
        if (op == OpGNUShuffle) n++;
        else if (op >= OpGNUElect && op <= 366) return 0;   // (366: OpGroupNonUniformQuadSwap, the last of them)
        i += len;
    }
    return n > 0;
}
// vka_spv_quad_shuffle: a pixel shader's subgroup shuffles within its own quad, read through quad operations. Maxwell takes a pixel shader's derivatives by exchanging values
// within the 2x2 quad (SHFL.BFLY by 1 and 2), which the translator emits as OpGroupNonUniformShuffle at index lane ^ 1 / lane ^ 2. Vulkan has helper invocations (the
// quad's pixels outside the primitive) take part in quad operations, not in the other subgroup operations: Turnip leaves them out of a shuffle, so a pixel whose partner is
// a helper read an undefined value, one pixel in each quad along every triangle edge (Orbitals: white dots on its pipes' base colour, "the polygons showing"). Each scalar
// shuffle whose index lies in the reader's quad ((index ^ lane) < 4) takes the value of OpGroupNonUniformQuadBroadcast at quad index index & 3 (a quad's index is its
// lane & 3: Vulkan's quad layout); any other index keeps the shuffle. Needs the module's SubgroupLocalInvocationId input (the translator's shuffle helper loads it); without
// it, or without a scalar 32-bit shuffle, NULL with *changed 0 and err empty
enum { QS_Capability = 17, QS_BitwiseXor = 198, QS_BitwiseAnd = 199, QS_QuadBroadcast = 365, QS_CapQuad = 68 };
uint32_t *vka_spv_quad_shuffle(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    uint8_t *scalar = NULL; vec_t o = {0}; *changed = 0; err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return NULL; }
    uint32_t bound = w[3], nb = bound;
    if (!(scalar = calloc(bound, 1))) { snprintf(err, errn, "out of memory"); return NULL; }
    uint32_t lane_bi = 0, lane_var = 0, lane_ptr = 0, lane_t = 0, t_u32 = 0, t_bool = 0; size_t first_fn = nw, after_caps = 5; int quad_cap = 0, any = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == QS_Capability) { after_caps = i + len; quad_cap |= len >= 2 && w[i + 1] == QS_CapQuad; }
        else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BISubgroupLocalInvocationId) lane_bi = w[i + 1];
        else if ((op == OpTypeInt || op == OpTypeFloat) && len >= 3 && w[i + 1] < bound && w[i + 2] == 32) { scalar[w[i + 1]] = 1; if (op == OpTypeInt && len >= 4 && !w[i + 3]) t_u32 = w[i + 1]; }
        else if (op == OpTypeBool && len >= 2) t_bool = w[i + 1];
        else if (op == OpVariable && len >= 4 && lane_bi && w[i + 2] == lane_bi) { lane_var = w[i + 2]; lane_ptr = w[i + 1]; }
        else if (op == OpFunction && first_fn == nw) first_fn = i;
        else if (op == OpGNUShuffle && len >= 6 && w[i + 1] < bound && scalar[w[i + 1]]) any = 1;
        i += len;
    }
    for (size_t i = 5; i < first_fn && lane_ptr; i += w[i] >> 16) if ((w[i] & 0xffff) == OpTypePointer && (w[i] >> 16) >= 4 && w[i + 1] == lane_ptr) lane_t = w[i + 3];
    if (!any || !lane_var || !lane_t || lane_t >= bound || !scalar[lane_t]) { free(scalar); return NULL; }   // nothing to do
    uint32_t mk_bool = t_bool ? 0 : nb++, mk_u32 = t_u32 ? 0 : nb++; if (!t_bool) t_bool = mk_bool; if (!t_u32) t_u32 = mk_u32;
    uint32_t c[4] = {nb, nb + 1, nb + 2, nb + 3}, cmask = nb + 4; nb += 5;   // uint 0..3, ~3
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (i == after_caps && !quad_cap) { uint32_t x[2] = {2u << 16 | QS_Capability, QS_CapQuad}; if (!put_n(&o, x, 2)) FAIL("out of memory"); }
        if (i == first_fn) {
            if (mk_bool) { uint32_t x[2] = {2u << 16 | OpTypeBool, mk_bool}; if (!put_n(&o, x, 2)) FAIL("out of memory"); }
            if (mk_u32) { uint32_t x[4] = {4u << 16 | OpTypeInt, mk_u32, 32, 0}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            for (int k = 0; k < 4; k++) { uint32_t x[4] = {4u << 16 | OpConstant, t_u32, c[k], (uint32_t)k}; if (!put_n(&o, x, 4)) FAIL("out of memory"); }
            uint32_t x[4] = {4u << 16 | OpConstant, t_u32, cmask, ~3u}; if (!put_n(&o, x, 4)) FAIL("out of memory");
        }
        if (i > first_fn && op == OpGNUShuffle && len >= 6 && w[i + 1] < bound && scalar[w[i + 1]]) {
            uint32_t rt = w[i + 1], r = w[i + 2], sc = w[i + 3], v = w[i + 4], ix = w[i + 5];
            uint32_t l = nb++, x = nb++, hi = nb++, inq = nb++, q = nb++, b[4], e[4], s[4], sh = nb++;
            for (int k = 0; k < 4; k++) { b[k] = nb++; e[k] = nb++; s[k] = nb++; }
            uint32_t a[] = {4u << 16 | OpLoad, lane_t, l, lane_var, 5u << 16 | QS_BitwiseXor, t_u32, x, ix, l, 5u << 16 | QS_BitwiseAnd, t_u32, hi, x, cmask,
                            5u << 16 | OpIEqual, t_bool, inq, hi, c[0], 5u << 16 | QS_BitwiseAnd, t_u32, q, ix, c[3]};
            if (!put_n(&o, a, sizeof a / 4)) FAIL("out of memory");
            for (int k = 0; k < 4; k++) { uint32_t y[6] = {6u << 16 | QS_QuadBroadcast, rt, b[k], sc, v, c[k]}; if (!put_n(&o, y, 6)) FAIL("out of memory"); }
            s[0] = b[0];
            for (int k = 1; k < 4; k++) { uint32_t y[11] = {5u << 16 | OpIEqual, t_bool, e[k], q, c[k], 6u << 16 | OpSelect, rt, s[k], e[k], b[k], s[k - 1]}; if (!put_n(&o, y, 11)) FAIL("out of memory"); }
            uint32_t z[12] = {6u << 16 | OpGNUShuffle, rt, sh, sc, v, ix, 6u << 16 | OpSelect, rt, r, inq, s[3], sh};
            if (!put_n(&o, z, 12)) FAIL("out of memory");
            i += len; *changed = 1; continue;
        }
        if (!put_n(&o, w + i, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    free(scalar);
    *out_nw = o.n; return o.w;
fail:
    free(scalar); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_kill_demote: a pixel shader's early discard ahead of implicit derivatives, made a demotion to a helper invocation. The translator emits an early discard
// (`@P0 KILL`, `@P0 BRA` to one) as a selection whose kill block ends in OpKill and whose other branch is the rest of the shader: the discarded lanes skip the body, so
// implicit derivatives in B run while the quad's lanes are on different branches (undefined in SPIR-V). Both Turnip and Qualcomm's driver read stale or wrong values from the
// discarded lane: mips 5-11 on alpha-tested material permutations (foliage among them) in Elden Ring, their BC1 alpha cut-outs lost, and on Turnip a different picture from
// run to run. Demoting to a helper invocation and continuing through the body keeps the discarded lane in its quad so the survivors' implicit LOD is right (as Metal 2.3's
// discard_fragment does). Taken: a header H (OpSelectionMerge M, OpBranchConditional) to two blocks K and B, K reached only from H and holding nothing but stores to Function
// variables and OpKill (or OpTerminateInvocation), B reached only from H with no OpPhi, M being K or B, neither the merge or continue target of another header (B of none
// when M is K), and some implicit-derivative instruction reachable from B while no block reachable from B has a group or subgroup operation (quad operations included), a
// writing atomic, an invocation interlock or a function call (a helper's part in those is not a live lane's; a callee is not followed), in a fragment entry point's own
// function (not one that is called: its caller would run on). K's OpKill becomes OpDemoteToHelperInvocation and OpBranch B, so the demoted lane runs the body as a helper
// (its stores to memory and its outputs have no effect; its Function variables still update); when M is K, H's merge moves to B; and whenever K appears after B in the
// function, K is moved to just before B (its only dominator is H). The module gets the DemoteToHelperInvocation capability, and below SPIR-V 1.6 the
// SPV_EXT_demote_to_helper_invocation extension. Left alone: a module with a non-fragment entry point, OpIsHelperInvocationEXT or the HelperInvocation built-in (each would
// see the demotion).
enum { KD_Extension = 10, KD_Capability = 17, KD_CapDemote = 5379, KD_Demote = 5380, KD_IsHelper = 5381, KD_ModelFragment = 4, KD_SCFunction = 7, KD_DecBuiltIn = 11,
       KD_BIHelper = 23 };
static int kd_deriv(uint32_t op) {   // takes implicit derivatives across the quad: OpImageSample*ImplicitLod, OpImageQueryLod, OpDPdx … OpFwidthCoarse, the sparse samples
    return op == 87 || op == 89 || op == 91 || op == 93 || op == 105 || (op >= 207 && op <= 215) || op == 305 || op == 307 || op == 309 || op == 311;
}
static int kd_unsafe(uint32_t op) {   // group and subgroup operations, atomics that write, fragment invocation interlocks
    return (op >= 259 && op <= 271) || (op >= 333 && op <= 366) || op == 4421 || op == 4422 || (op >= 4428 && op <= 4432) || (op >= 5000 && op <= 5007) || op == 5110 || op == 5111
        || op == 5296 || op == 5364 || op == 5365 || (op >= 6401 && op <= 6408) || (op >= 228 && op <= 242) || op == 318 || op == 319 || op == 5614 || op == 5615 || op == 6035;
}
// A block: its words [start, end), its terminator's and OpSelectionMerge / OpLoopMerge's words (0: none), its function's id, how many times it is a merge or continue
// target (tgt_hdr: the header, when once), an OpSwitch case literal's words; kill: only stores to Function variables, then OpKill; entry: in an entry point's function
// that is not called
typedef struct {
    uint32_t start, end, term, merge, label, fn, npred, ntgt, tgt_hdr, lit;
    uint8_t deriv, unsafe, phi, kill, entry;
} kd_blk;
static int kd_succ(const uint32_t *w, const kd_blk *b, uint32_t k, uint32_t *out) {   // 1 with b's successor k (its label) in *out, 0 past the last
    uint32_t t = b->term, op = w[t] & 0xffff, len = w[t] >> 16;
    if (op == OpBranch) { if (k || len < 2) return 0; *out = w[t + 1]; return 1; }
    if (op == OpBranchConditional) { if (k >= 2 || len < 4) return 0; *out = w[t + 2 + k]; return 1; }
    if (op != OpSwitch || len < 3) return 0;
    if (!k) { *out = w[t + 2]; return 1; }
    size_t at = 3 + (size_t)(k - 1) * (b->lit + 1) + b->lit;
    if (at >= len) return 0;
    *out = w[t + at]; return 1;
}
uint32_t *vka_spv_kill_demote(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    static const char ext_name[36] = "SPV_EXT_demote_to_helper_invocation";
    uint8_t *idf = NULL; uint32_t *vt = NULL, *iw = NULL, *bof = NULL, *seen = NULL, *stack = NULL, *role = NULL, *before = NULL, *hmerge = NULL; kd_blk *b = NULL; vec_t o = {0};
    size_t nb = 0, cap = 0; int sites = 0; uint32_t stamp = 0;
    *changed = 0; *out_nw = 0; if (errn) err[0] = 0;
    if (nw < 5 || w[0] != 0x07230203) FAIL("not SPIR-V");
    if (nw > UINT32_MAX) FAIL("module too large");
    uint32_t bound = w[3];
    if (!bound || bound > 0x400000) FAIL("invalid ID bound %u", bound);
    if (!(idf = calloc(bound, 1)) || !(vt = calloc(bound, 4)) || !(iw = calloc(bound, 4)) || !(bof = calloc(bound, 4))) FAIL("out of memory");
    // Pass 1: the module's facts, and its blocks (idf per id: 1 a Function variable, 2 an entry point, 4 a function called)
    size_t after_caps = 0, after_exts = 0; int frag = 0, other = 0, has_cap = 0, has_ext = 0, refuse = 0, in_fn = 0; uint32_t fn = 0, cur = UINT32_MAX, tail = UINT32_MAX;
    for (size_t i = 5; i < nw;) {
        uint32_t len = w[i] >> 16, op = w[i] & 0xffff;
        if (!len || len > nw - i) FAIL("bad instruction at word %zu", i);
        if (op == KD_Capability && len >= 2) { after_caps = i + len; has_cap |= w[i + 1] == KD_CapDemote; }
        else if (op == KD_Extension) { after_exts = i + len; has_ext |= len == 10 && !memcmp(w + i + 1, ext_name, sizeof ext_name); }
        else if (op == OpEntryPoint && len >= 3) { if (w[i + 1] == KD_ModelFragment) frag = 1; else other = 1; if (w[i + 2] < bound) idf[w[i + 2]] |= 2; }
        else if (op == OpDecorate && len >= 4 && w[i + 2] == KD_DecBuiltIn && w[i + 3] == KD_BIHelper) refuse = 1;
        else if (op == KD_IsHelper) refuse = 1;
        else if (op == OpFunctionCall && len >= 4 && w[i + 3] < bound) idf[w[i + 3]] |= 4;
        else if (op == OpTypeInt && len >= 3 && w[i + 1] < bound) iw[w[i + 1]] = w[i + 2];
        else if (op == OpVariable && len >= 4 && w[i + 2] < bound && w[i + 3] == KD_SCFunction) idf[w[i + 2]] |= 1;
        if ((op == OpUndef || (op >= OpConstantTrue && op <= OpSpecConstantOp) || (in_fn && !no_result(op))) && len >= 3 && w[i + 2] < bound) vt[w[i + 2]] = w[i + 1];
        if (op == OpFunction) { if (in_fn || len < 3 || !w[i + 2] || w[i + 2] >= bound) FAIL("bad OpFunction at word %zu", i); in_fn = 1; fn = w[i + 2]; }
        else if (op == OpLabel) {
            if (!in_fn || len < 2 || !w[i + 1] || w[i + 1] >= bound || bof[w[i + 1]]) FAIL("bad OpLabel at word %zu", i);
            if (cur != UINT32_MAX) FAIL("block %u without a terminator", b[cur].label);
            if (tail != UINT32_MAX) b[tail].end = (uint32_t)i;
            if (nb == cap) { size_t c = cap ? 2 * cap : 256; kd_blk *p = realloc(b, c * sizeof *b); if (!p) FAIL("out of memory"); b = p; cap = c; }
            memset(&b[nb], 0, sizeof *b);
            b[nb].start = (uint32_t)i; b[nb].label = w[i + 1]; b[nb].fn = fn; b[nb].kill = 1; b[nb].lit = 1;
            bof[w[i + 1]] = (uint32_t)nb + 1; cur = tail = (uint32_t)nb++;
        } else if (op == OpFunctionEnd) {
            if (!in_fn || cur != UINT32_MAX) FAIL("bad OpFunctionEnd at word %zu", i);
            if (tail != UINT32_MAX) b[tail].end = (uint32_t)i;
            in_fn = 0; tail = UINT32_MAX;
        } else if (cur != UINT32_MAX) {   // inside a block, before its terminator
            kd_blk *k = &b[cur];
            k->phi |= op == OpPhi; k->deriv |= kd_deriv(op); k->unsafe |= kd_unsafe(op) || op == OpFunctionCall;
            if (op == OpSelectionMerge || op == OpLoopMerge) k->merge = (uint32_t)i;
            if (!(op == OpStore && len >= 3 && w[i + 1] < bound && (idf[w[i + 1]] & 1)) && !((op == OpKill || op == OpTerminateInvocation) && len == 1)) k->kill = 0;
            if (is_term(op)) {
                if ((op == OpBranch && len < 2) || (op == OpBranchConditional && len < 4) || (op == OpSwitch && len < 3)) FAIL("bad terminator at word %zu", i);
                k->term = (uint32_t)i; cur = UINT32_MAX;
                if (op == OpSwitch && len >= 3) {   // a case's literal: one word for a selector of up to 32 bits, two for 64
                    uint32_t t = w[i + 1] < bound ? vt[w[i + 1]] : 0, bits = t < bound ? iw[t] : 0;
                    if (!bits || bits > 64) FAIL("OpSwitch at word %zu: selector of unknown width", i);
                    k->lit = bits > 32 ? 2 : 1;
                    if ((len - 3) % (k->lit + 1)) FAIL("bad OpSwitch at word %zu", i);
                }
            }
        }
        i += len;
    }
    if (in_fn) FAIL("function without OpFunctionEnd");
    for (uint32_t j = 0; j < nb; j++) b[j].entry = (idf[b[j].fn] & 6) == 2;
    if (!frag || other || refuse || !nb) goto none;
    if (!after_caps) FAIL("no OpCapability");
    // Pass 2: predecessors, and the merge and continue targets
    for (uint32_t j = 0; j < nb; j++) {
        uint32_t s;
        for (uint32_t k = 0; kd_succ(w, &b[j], k, &s); k++) {
            if (!s || s >= bound || !bof[s] || b[bof[s] - 1].fn != b[j].fn) FAIL("block %u branches to %u, not a block of its function", b[j].label, s);
            b[bof[s] - 1].npred++;
        }
        if (!b[j].merge) continue;
        uint32_t m = b[j].merge, n = (w[m] & 0xffff) == OpLoopMerge ? 2 : 1;
        for (uint32_t x = 0; x < n; x++) {
            uint32_t t = (w[m] >> 16) > 1 + x ? w[m + 1 + x] : 0;
            if (!t || t >= bound || !bof[t] || b[bof[t] - 1].fn != b[j].fn) FAIL("block %u merges to %u, not a block of its function", b[j].label, t);
            kd_blk *k = &b[bof[t] - 1]; k->ntgt++; k->tgt_hdr = j;
        }
    }
    // Pass 3: the sites (role[K] = B's index + 1; role[H] = the merge's new label when it moves; before[B] = K's index + 1 when K moves before B)
    if (!(seen = calloc(nb, 4)) || !(stack = malloc(nb * 4)) || !(role = calloc(nb, 4)) || !(before = calloc(nb, 4)) || !(hmerge = calloc(nb, 4))) FAIL("out of memory");
    for (uint32_t h = 0; h < nb; h++) {
        uint32_t t = b[h].term, m = b[h].merge;
        if (!b[h].entry || (w[t] & 0xffff) != OpBranchConditional || (w[t] >> 16) < 4 || !m || (w[m] & 0xffff) != OpSelectionMerge || (w[m] >> 16) < 3 || m + (w[m] >> 16) != t) continue;
        uint32_t M = w[m + 1];
        for (int side = 0; side < 2; side++) {
            uint32_t kl = w[t + 2 + side], bl = w[t + 3 - side], ki = bof[kl] - 1, bi = bof[bl] - 1;
            if (kl == bl || ki == h || bi == h || (M != kl && M != bl)) continue;
            const kd_blk *K = &b[ki], *B = &b[bi];
            if (!K->kill || K->npred != 1 || (K->ntgt && !(M == kl && K->ntgt == 1 && K->tgt_hdr == h))) continue;
            if (B->npred != 1 || B->phi || (M == bl ? !(B->ntgt == 1 && B->tgt_hdr == h) : B->ntgt != 0)) continue;
            int deriv = 0, unsafe = 0; size_t sp = 0;   // everything the demoted lane runs from B on
            stack[sp++] = bi; seen[bi] = ++stamp;
            while (sp && !unsafe) {
                const kd_blk *x = &b[stack[--sp]]; uint32_t s;
                deriv |= x->deriv; unsafe |= x->unsafe;
                for (uint32_t k = 0; kd_succ(w, x, k, &s); k++) if (seen[bof[s] - 1] != stamp) { seen[bof[s] - 1] = stamp; stack[sp++] = bof[s] - 1; }
            }
            if (!deriv || unsafe) continue;
            role[ki] = bi + 1;
            if (M == kl) hmerge[h] = bl;
            if (K->start > B->start) before[bi] = ki + 1;
            sites++;
            break;
        }
    }
    if (!sites) goto none;
    // Pass 4: the module with each site rewritten, and the capability (and extension) declared
    int need_ext = w[1] < 0x00010600u && !has_ext;
    uint32_t xcap[2] = {2u << 16 | KD_Capability, KD_CapDemote}, xext[10] = {10u << 16 | KD_Extension};
    memcpy(xext + 1, ext_name, sizeof ext_name);
    int ok = put_n(&o, w, 5);
    for (size_t i = 5, j = 0; ok && i < nw;) {
        if (i == after_caps) {
            if (!has_cap) ok = put_n(&o, xcap, 2);
            if (ok && need_ext && !after_exts) ok = put_n(&o, xext, 10);
        }
        if (ok && i == after_exts && need_ext) ok = put_n(&o, xext, 10);
        if (j < nb && i == b[j].start) {
            for (int pass = 0; pass < 2 && ok; pass++) {   // a moved K before its B, then the block itself (unless it is a moved K)
                uint32_t x = pass ? (uint32_t)j : before[j] ? before[j] - 1 : UINT32_MAX;
                if (x == UINT32_MAX || (pass && role[x] && before[role[x] - 1] == x + 1)) continue;
                const kd_blk *k = &b[x]; size_t at = o.n;
                if (role[x]) {
                    uint32_t y[3] = {1u << 16 | KD_Demote, 2u << 16 | OpBranch, b[role[x] - 1].label};
                    ok = put_n(&o, w + k->start, k->term - k->start) && put_n(&o, y, 3) && put_n(&o, w + k->term + 1, k->end - k->term - 1);
                } else {
                    ok = put_n(&o, w + k->start, k->end - k->start);
                    if (ok && hmerge[x]) o.w[at + (k->merge - k->start) + 1] = hmerge[x];
                }
            }
            i = b[j].end; j++; continue;
        }
        uint32_t len = w[i] >> 16;
        ok = ok && put_n(&o, w + i, len); i += len;
    }
    if (!ok) FAIL("out of memory");
    free(idf); free(vt); free(iw); free(bof); free(seen); free(stack); free(role); free(before); free(hmerge); free(b);
    *changed = sites; *out_nw = o.n; return o.w;
none:
    free(idf); free(vt); free(iw); free(bof); free(seen); free(stack); free(role); free(before); free(hmerge); free(b);
    return NULL;
fail:
    free(idf); free(vt); free(iw); free(bof); free(seen); free(stack); free(role); free(before); free(hmerge); free(b); free(o.w);
    return NULL;
#undef FAIL
}

// vka_spv_half_bcast: a shuffle that reads lane k of the reader's own 32-lane half, index (SubgroupLocalInvocationId & ~31) | k with a constant k < 32 (the translator's
// form of a Maxwell warp shuffle of a constant lane, in a subgroup of 64 or 128), becomes OpGroupNonUniformBroadcast of the constant lanes k and 32 + k (and 64 + k,
// 96 + k at 128) and an OpSelect on the reader's half. Turnip (ir3) has no shuffle instruction with a per-lane index: each such shuffle is a loop of rotates (Ocarina
// of Time's foliage task and mesh forms have 32 each; ~1.86 ms a task dispatch), while a broadcast of a constant lane needs none. Same value for every active reader:
// the broadcasts are not in a branch, and an inactive source lane is undefined in both forms. Only scalar results (int, float, bool) at exactly that index change, and
// only when the module's SubgroupLocalInvocationId is one variable, a uint, and the index reads that variable (the selects load it again); every other shuffle is left
// as it is, and a module with more than one such variable is left whole. sg_size must be the subgroup size the module runs at (vka_half_bcast_size): run at a larger one,
// a reader in a slice past the ones the selects cover takes a lower slice's lane
static uint32_t hb_unwrap_bitcast(const uint32_t *w, const uint32_t *def_off, uint32_t bound, uint32_t id) {
    for (int d = 0; d < 8 && id < bound && def_off[id]; d++) {
        size_t off = def_off[id];
        if ((w[off] & 0xffff) != OpBitcast || (w[off] >> 16) < 4) break;
        id = w[off + 3];
    }
    return id;
}

static int hb_const_u32(const uint32_t *w, const uint32_t *def_off, uint32_t bound, const uint8_t *is_i32, uint32_t id, uint32_t *val) {
    if (id >= bound || !def_off[id]) return 0;
    size_t off = def_off[id];
    if ((w[off] & 0xffff) != OpConstant || (w[off] >> 16) < 4) return 0;
    uint32_t ty = w[off + 1];
    if (ty >= bound || !is_i32[ty]) return 0;
    *val = w[off + 3];
    return 1;
}

static int hb_match_idx(const uint32_t *w, const uint32_t *def_off, uint32_t bound, const uint8_t *is_i32, uint32_t sgl_var, uint32_t idx_id, uint32_t *k_out) {
    enum { OpBitwiseOr = 197, OpBitwiseAnd = 199 };
    uint32_t id = hb_unwrap_bitcast(w, def_off, bound, idx_id);
    if (id >= bound || !def_off[id]) return 0;
    size_t off = def_off[id];
    uint32_t op = w[off] & 0xffff, len = w[off] >> 16;
    uint32_t k = 0;
    if (op == OpBitwiseOr && len >= 5) {
        uint32_t a = w[off + 3], b = w[off + 4], kv = 0, next = 0;
        if (hb_const_u32(w, def_off, bound, is_i32, a, &kv) && kv < 32) { k = kv; next = b; }
        else if (hb_const_u32(w, def_off, bound, is_i32, b, &kv) && kv < 32) { k = kv; next = a; }
        else return 0;
        id = hb_unwrap_bitcast(w, def_off, bound, next);
        if (id >= bound || !def_off[id]) return 0;
        off = def_off[id]; op = w[off] & 0xffff; len = w[off] >> 16;
    }
    if (op != OpBitwiseAnd || len < 5) return 0;
    uint32_t a = w[off + 3], b = w[off + 4], mask = 0, lane_id = 0;
    if (hb_const_u32(w, def_off, bound, is_i32, a, &mask) && mask == 0xffffffe0u) lane_id = b;
    else if (hb_const_u32(w, def_off, bound, is_i32, b, &mask) && mask == 0xffffffe0u) lane_id = a;
    else return 0;
    lane_id = hb_unwrap_bitcast(w, def_off, bound, lane_id);
    if (lane_id >= bound || !def_off[lane_id]) return 0;
    size_t loff = def_off[lane_id];
    if ((w[loff] & 0xffff) != OpLoad || (w[loff] >> 16) < 4) return 0;
    if (w[loff + 3] != sgl_var) return 0;   // the variable the selects load again (vka_spv_half_bcast checked it is the only one, and a uint)
    *k_out = k;
    return 1;
}

uint32_t *vka_spv_half_bcast(const uint32_t *w, size_t nw, uint32_t sg_size, size_t *out_nw, int *rewritten, char *err, size_t errn) {
#define FAIL(...) do { if (err && errn) snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
    enum { OpCapability = 17, CapGNUBallot = 64, OpULessThan = 176, OpShiftRightLogical = 194, OpBitwiseAnd = 199, ScopeSubgroup = 3 };
    if (rewritten) *rewritten = 0;
    if (err && errn) err[0] = 0;
    if (sg_size != 32 && sg_size != 64 && sg_size != 128) return NULL;
    uint32_t *def_off = NULL; uint8_t *is_i32 = NULL, *bi_sgl = NULL; vec_t o = {0};
    if (nw < 5 || w[0] != 0x07230203) FAIL("not SPIR-V");
    uint32_t bound = w[3], nb = bound;
    def_off = calloc(bound, sizeof(uint32_t));
    is_i32 = calloc(bound, 1); bi_sgl = calloc(bound, 1);
    if (!def_off || !is_i32 || !bi_sgl) FAIL("out of memory");

    uint32_t t_u32 = 0, t_bool = 0, sgl_var = 0, sgl_ptr = 0, u32_c[128] = {0};
    int has_ballot_cap = 0, n_sgl = 0;
    size_t last_cap = 0, first_fn = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpCapability && len >= 2) {
            last_cap = i + len;
            if (w[i + 1] == CapGNUBallot) has_ballot_cap = 1;
        } else if (op == OpDecorate && len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BISubgroupLocalInvocationId && w[i + 1] < bound) {
            bi_sgl[w[i + 1]] = 1;
        } else if (op == OpTypeBool && len >= 2) {
            t_bool = w[i + 1];
        } else if (op == OpTypeInt && len >= 4 && w[i + 2] == 32 && w[i + 1] < bound) {
            is_i32[w[i + 1]] = 1;
            if (w[i + 3] == 0) t_u32 = w[i + 1];
        } else if (op == OpFunction && first_fn == nw) {
            first_fn = i;
        }
        // Record result-defining instructions for index/type/constant matching
        if (op == OpTypeInt || op == OpTypeFloat || op == OpTypeBool || op == 32 /*OpTypePointer*/) {
            if (len >= 2 && w[i + 1] < bound) def_off[w[i + 1]] = (uint32_t)i;
        } else if (op == OpConstant || op == OpVariable || op == OpLoad || op == OpBitcast || op == 197 /*OpBitwiseOr*/ || op == OpBitwiseAnd) {
            if (len >= 3 && w[i + 2] < bound) def_off[w[i + 2]] = (uint32_t)i;
            if (op == OpVariable && len >= 4 && w[i + 2] < bound && bi_sgl[w[i + 2]]) { sgl_var = w[i + 2]; sgl_ptr = w[i + 1]; n_sgl++; }
            if (op == OpConstant && len >= 4 && t_u32 && w[i + 1] == t_u32 && w[i + 3] < 128) u32_c[w[i + 3]] = w[i + 2];
        }
        i += len;
    }

    // More than one SubgroupLocalInvocationId variable (Vulkan allows one per entry point; a module of several is not the converter's): left whole (review 2026-12-05)
    if (n_sgl != 1) sgl_var = 0;
    // The new loads read the variable as uint: a module that declares SubgroupLocalInvocationId with another type (int) is left as it is (review 2026-12-05)
    if (sgl_var && (sgl_ptr >= bound || !def_off[sgl_ptr] || (w[def_off[sgl_ptr]] & 0xffff) != 32 || w[def_off[sgl_ptr] + 3] != t_u32)) sgl_var = 0;
    if (!sgl_var || !t_u32) { free(def_off); free(is_i32); free(bi_sgl); return NULL; }

    int matches = 0;
    uint8_t need_c[128] = {0};
    for (size_t i = first_fn; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (op == OpGNUShuffle && len >= 6) {
            uint32_t rt = w[i + 1], scope = w[i + 3], idx = w[i + 5], sv = 0, k = 0;
            uint32_t rtop = (rt < bound && def_off[rt]) ? (w[def_off[rt]] & 0xffff) : 0;
            if ((rtop == OpTypeInt || rtop == OpTypeFloat || rtop == OpTypeBool)
                && hb_const_u32(w, def_off, bound, is_i32, scope, &sv) && sv == ScopeSubgroup
                && hb_match_idx(w, def_off, bound, is_i32, sgl_var, idx, &k)) {
                matches++;
                need_c[k] = 1;
                if (sg_size >= 64) { need_c[32 + k] = 1; need_c[32] = 1; }
                if (sg_size == 128) { need_c[64 + k] = 1; need_c[96 + k] = 1; need_c[0] = 1; need_c[1] = 1; need_c[2] = 1; need_c[5] = 1; }
            }
        }
        i += len;
    }
    if (!matches) { free(def_off); free(is_i32); free(bi_sgl); return NULL; }

    uint32_t mk_bool = (sg_size > 32 && !t_bool) ? nb++ : 0;
    if (mk_bool) t_bool = mk_bool;
    uint32_t mk_c[128] = {0};
    for (int c = 0; c < 128; c++) if (need_c[c] && !u32_c[c]) u32_c[c] = mk_c[c] = nb++;

    if (!put_n(&o, w, 5)) FAIL("out of memory");
    int nrw = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!has_ballot_cap && i == last_cap && last_cap >= 5) {
            uint32_t cap[2] = {2u << 16 | OpCapability, CapGNUBallot};
            if (!put_n(&o, cap, 2)) FAIL("out of memory");
            has_ballot_cap = 1;
        }
        if (i == first_fn) {
            if (mk_bool) { uint32_t x[2] = {2u << 16 | OpTypeBool, mk_bool}; if (!put_n(&o, x, 2)) FAIL("out of memory"); }
            for (int c = 0; c < 128; c++) if (mk_c[c]) {
                uint32_t x[4] = {4u << 16 | OpConstant, t_u32, mk_c[c], (uint32_t)c};
                if (!put_n(&o, x, 4)) FAIL("out of memory");
            }
        }
        if (i >= first_fn && op == OpGNUShuffle && len >= 6) {
            uint32_t rt = w[i + 1], r = w[i + 2], scope = w[i + 3], val = w[i + 4], idx = w[i + 5], sv = 0, k = 0;
            uint32_t rtop = (rt < bound && def_off[rt]) ? (w[def_off[rt]] & 0xffff) : 0;
            if ((rtop == OpTypeInt || rtop == OpTypeFloat || rtop == OpTypeBool)
                && hb_const_u32(w, def_off, bound, is_i32, scope, &sv) && sv == ScopeSubgroup
                && hb_match_idx(w, def_off, bound, is_i32, sgl_var, idx, &k)) {
                if (sg_size == 32) {
                    uint32_t x[6] = {6u << 16 | OpGNUBroadcast, rt, r, scope, val, u32_c[k]};
                    if (!put_n(&o, x, 6)) FAIL("out of memory");
                } else if (sg_size == 64) {
                    uint32_t b0 = nb++, b1 = nb++, lane = nb++, cond = nb++;
                    uint32_t x[] = {
                        6u << 16 | OpGNUBroadcast, rt, b0, scope, val, u32_c[k],
                        6u << 16 | OpGNUBroadcast, rt, b1, scope, val, u32_c[32 + k],
                        4u << 16 | OpLoad, t_u32, lane, sgl_var,
                        5u << 16 | OpULessThan, t_bool, cond, lane, u32_c[32],
                        6u << 16 | OpSelect, rt, r, cond, b0, b1
                    };
                    if (!put_n(&o, x, sizeof x / 4)) FAIL("out of memory");
                } else {
                    uint32_t b0 = nb++, b1 = nb++, b2 = nb++, b3 = nb++;
                    uint32_t lane = nb++, half = nb++, bit0 = nb++, is_even = nb++, lo = nb++, hi = nb++, is_first2 = nb++;
                    uint32_t x[] = {
                        6u << 16 | OpGNUBroadcast, rt, b0, scope, val, u32_c[k],
                        6u << 16 | OpGNUBroadcast, rt, b1, scope, val, u32_c[32 + k],
                        6u << 16 | OpGNUBroadcast, rt, b2, scope, val, u32_c[64 + k],
                        6u << 16 | OpGNUBroadcast, rt, b3, scope, val, u32_c[96 + k],
                        4u << 16 | OpLoad, t_u32, lane, sgl_var,
                        5u << 16 | OpShiftRightLogical, t_u32, half, lane, u32_c[5],
                        5u << 16 | OpBitwiseAnd, t_u32, bit0, half, u32_c[1],
                        5u << 16 | OpIEqual, t_bool, is_even, bit0, u32_c[0],
                        6u << 16 | OpSelect, rt, lo, is_even, b0, b1,
                        6u << 16 | OpSelect, rt, hi, is_even, b2, b3,
                        5u << 16 | OpULessThan, t_bool, is_first2, half, u32_c[2],
                        6u << 16 | OpSelect, rt, r, is_first2, lo, hi
                    };
                    if (!put_n(&o, x, sizeof x / 4)) FAIL("out of memory");
                }
                nrw++;
                i += len; continue;
            }
        }
        if (!put_n(&o, w + i, len)) FAIL("out of memory");
        i += len;
    }
    if (!has_ballot_cap) FAIL("no OpCapability section");
    o.w[3] = nb;
    free(def_off); free(is_i32); free(bi_sgl);
    if (rewritten) *rewritten = nrw;
    *out_nw = o.n;
    return o.w;
fail:
    free(def_off); free(is_i32); free(bi_sgl); free(o.w);
    return NULL;
#undef FAIL
}

// Rewritten for size s, a module run at a larger size gives the readers past the slices the selects cover a lower slice's lane, so the size must be the one the pipeline
// runs at: the compute stage's pin when the form's pipeline requires it (an entry with DMSH_VK_F_SUBGROUP, vka_pso.c cs_build), else the device's size when it cannot vary
// (minSubgroupSize = maxSubgroupSize; a SPIR-V 1.6 compute module without a required size may run at any size in that range). And the broadcasts need the ballot class in
// compute, also when DM_VK_HALF_BCAST=1 forces the rewrite on (review 2026-12-05)
uint32_t vka_half_bcast_size(const vka_half_bcast_in *in, const char **why) {
    const char *dummy; if (!why) why = &dummy;
    *why = "";
    if (!(in->stages & VKA_HB_COMPUTE_BIT)) { *why = "the device has no subgroup operations in compute"; return 0; }
    if (!(in->ops & VKA_HB_BALLOT_BIT)) { *why = "the device has no subgroup ballot operations (OpGroupNonUniformBroadcast)"; return 0; }
    uint32_t sg = in->entry_subgroup && in->pin ? in->pin : in->min == in->max ? in->size : 0;
    if (!sg) { *why = "the compute subgroup size varies and this form's pipeline does not require one"; return 0; }
    if (sg != 32 && sg != 64 && sg != 128) { *why = "the compute subgroup size is not 32, 64 or 128"; return 0; }
    return sg;
}

// Prove that every access uses the same uniform handle before the replay resolves the image on the CPU.
// The translator represents a pointer into this block as (address + offset - align_down(address)) >> 2.
enum { UI_ADD = 128, UI_SUB = 130, UI_SHR = 194, UI_AND = 199, UI_UMIN = 38 };
static const uint32_t *ui_def(const uint32_t *const *defs, uint32_t bound, uint32_t id, unsigned op, unsigned len) {
    for (unsigned i = 0; id < bound && defs[id] && i < 16; i++) {
        const uint32_t *x = defs[id]; unsigned code = x[0] & 0xffff, words = x[0] >> 16;
        if (code == op && words == len) return x;
        if ((code != OpBitcast && code != OpCopyObject) || words != 4) break;
        id = x[3];
    }
    return NULL;
}
static int ui_constant(const uint32_t *const *defs, uint32_t n, uint32_t id, uint32_t value) {
    const uint32_t *c = ui_def(defs, n, id, OpConstant, 4);
    return c && c[3] == value;
}
static int ui_driver_address(const uint32_t *const *defs, uint32_t n, uint32_t id, unsigned driver, unsigned row) {
    const uint32_t *ld = ui_def(defs, n, id, OpLoad, 4);
    const uint32_t *ac = ld ? ui_def(defs, n, ld[3], OpAccessChain, 7) : NULL;
    return ac && ac[3] == driver && ui_constant(defs, n, ac[4], 0)
           && ui_constant(defs, n, ac[5], row) && ui_constant(defs, n, ac[6], 0);
}
static int ui_offset(const uint32_t *const *defs, uint32_t n, uint32_t id, unsigned glsl,
                     unsigned drv, unsigned buf, unsigned row, unsigned align, unsigned count, unsigned *offset) {
    const uint32_t *min = ui_def(defs, n, id, OpExtInst, 7);
    if (!min || min[3] != glsl || min[4] != UI_UMIN || !ui_constant(defs, n, min[6], count - 1)) return 0;
    const uint32_t *mask = ui_def(defs, n, min[5], UI_AND, 5);
    if (!mask || !ui_constant(defs, n, mask[4], 0xfffff)) return 0;
    const uint32_t *ld = ui_def(defs, n, mask[3], OpLoad, 4);
    const uint32_t *ac = ld ? ui_def(defs, n, ld[3], OpAccessChain, 6) : NULL;
    if (!ac || ac[3] != buf || !ui_constant(defs, n, ac[4], 0)) return 0;
    const uint32_t *shr = ui_def(defs, n, ac[5], UI_SHR, 5);
    if (!shr || !ui_constant(defs, n, shr[4], 2)) return 0;
    const uint32_t *sub = ui_def(defs, n, shr[3], UI_SUB, 5);
    if (!sub) return 0;
    const uint32_t *base = ui_def(defs, n, sub[4], UI_AND, 5);
    if (!base || !ui_constant(defs, n, base[4], 0u - align) || !ui_driver_address(defs, n, base[3], drv, row)) return 0;
    uint32_t addr = sub[3], delta = 0;
    for (unsigned i = 0; i < 4; i++) {
        const uint32_t *add = ui_def(defs, n, addr, UI_ADD, 5);
        if (!add) break;
        const uint32_t *c = ui_def(defs, n, add[4], OpConstant, 4);
        if (!c) return 0;
        delta += c[3]; addr = add[3];
    }
    if (!ui_driver_address(defs, n, addr, drv, row) || delta > UINT16_MAX - 3 || (delta & 3)) return 0;
    *offset = delta; return 1;
}
int vka_spv_uniform_image(uint32_t *w, size_t nw, unsigned image_binding, unsigned driver_binding,
                          unsigned buffer_binding, unsigned driver_row, unsigned align, unsigned count, int scalar, unsigned *offset) {
    if (nw < 5 || w[0] != 0x07230203 || w[3] > nw || !align || (align & (align - 1)) || count < 2) return 0;
    uint32_t n = w[3], image = 0, drv = 0, buf = 0, glsl = 0, seen = 0, ptr = 0;
    const uint32_t **defs = calloc(n, sizeof *defs + 1);
    if (!defs) return 0;
    uint8_t *draw_set = (uint8_t *)(defs + n);
    int match = 0;
    for (size_t i = 5; i < nw;) {
        const uint32_t *x = w + i; unsigned op = x[0] & 0xffff, len = x[0] >> 16;
        if (!len || len > nw - i) goto done;
        if (op == OpDecorate && len == 4 && x[2] == DecDescriptorSet && x[1] < n && x[3] == 0) draw_set[x[1]] = 1;
        else if (op == OpExtInstImport && len == 6 && !memcmp(x + 2, "GLSL.std.450", 13)) glsl = x[1];
        else if (len >= 4 && x[2] < n && (op == OpLoad || op == OpAccessChain || op == OpExtInst || op == OpBitcast ||
                 op == OpCopyObject || op == OpConstant || op == UI_ADD || op == UI_SUB || op == UI_SHR || op == UI_AND))
            defs[x[2]] = x;
        i += len;
    }
    for (size_t i = 5; glsl && i < nw; i += w[i] >> 16) {
        const uint32_t *x = w + i;
        if ((x[0] & 0xffff) != OpDecorate || x[0] >> 16 != 4 || x[2] != DecBinding || x[1] >= n || !draw_set[x[1]]) continue;
        if (x[3] == image_binding) image = x[1];
        if (x[3] == driver_binding) drv = x[1];
        if (x[3] == buffer_binding) buf = x[1];
    }
    if (!image || !drv || !buf) goto done;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        const uint32_t *x = w + i; unsigned op = x[0] & 0xffff, len = x[0] >> 16;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len >= 4 && x[3] == image) {
            unsigned off;
            if (op != OpAccessChain || len != 5 || !ui_offset(defs, n, x[4], glsl, drv, buf, driver_row, align, count, &off) ||
                (seen && off != *offset)) goto done;
            if (ptr && x[1] != ptr) goto done;
            ptr = x[1]; seen++; *offset = off;
            if (x[2] >= n) goto done;
            if (scalar) draw_set[x[2]] = 2;
        }
    }
    if (!seen) goto done;
    if (scalar) {
        // Only lower a variable whose element pointers are used by loads directly.
        int ptr_declared = 0, variable_seen = 0, in_functions = 0;
        for (size_t i = 5; i < nw; i += w[i] >> 16) {
            const uint32_t *x = w + i; unsigned op = x[0] & 0xffff, len = x[0] >> 16;
            if (op == OpTypePointer && len == 4 && x[1] == ptr && x[2] == 0) ptr_declared = 1;
            if (op == OpVariable && len >= 4 && x[2] == image) {
                if (len != 4 || !ptr_declared || x[3] != 0) goto done;
                variable_seen = 1;
            }
            if ((op == OpName || op == OpDecorate || op == OpDecorateId) && len >= 2 && x[1] < n && draw_set[x[1]] == 2) goto done;
            if (op == OpFunction) in_functions = 1;
            if (!in_functions) continue;
            int direct_access = op == OpAccessChain && len == 5 && x[3] == image;
            for (unsigned j = 1; j < len; j++) {
                if (x[j] == image && !(direct_access && j == 3)) goto done;
                if (x[j] >= n || draw_set[x[j]] != 2) continue;
                if (!(direct_access && j == 2) && !(op == OpLoad && len == 4 && j == 3)) goto done;
            }
        }
        if (!variable_seen) goto done;
    }
    for (size_t i = 5; i < nw;) {
        uint32_t *x = w + i; unsigned op = x[0] & 0xffff, len = x[0] >> 16;
        if (op == OpAccessChain && len == 5 && x[3] == image) {
            if (scalar) for (unsigned j = 0; j < len; j++) x[j] = 1u << 16;  // OpNop
        } else if (scalar && op == OpVariable && len == 4 && x[2] == image) x[1] = ptr;
        else if (scalar && op == OpLoad && len == 4) {
            if (x[3] < n && draw_set[x[3]] == 2) x[3] = image;
        }
        i += len;
    }
    match = 1;
done:
    free(defs); return match;
}

// A guest reduction can retire lanes between rounds. Vulkan requires every
// invocation to reach each workgroup barrier. Recognize a linear suffix of
// "if (done) return" and straight-line rounds. Accumulate the exit predicates,
// guard each round's work, and reconverge *before* each barrier. Only pure
// integer expressions independent of the guarded work can cross rounds.
uint32_t *vka_spv_reduction_barriers(const uint32_t *w, size_t nw, size_t *out_nw) {
    enum { Barrier = 224, LogicalOr = 166, Mul = 132, NotEqual = 171, SignedGE = 175 };
    *out_nw = 0;
    if (nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > 0x400000) return NULL;
    uint32_t entry = 0, bt = 0, scope = 0, next = w[3];
    size_t start = 0, end = 0, last = 0;
    int main_fn = 0, exits = 0, barriers = 0;
    for (size_t i = 5, n; i < nw; i += n) {
        uint32_t op = w[i] & 65535;
        n = w[i] >> 16;
        if (!n || n > nw - i) return NULL;
        if (op == OpEntryPoint) {
            if (n < 4 || entry || w[i+1] != 5) return NULL;
            entry = w[i+2];
        }
        if (op == OpTypeBool && n == 2) bt = w[i+1];
        if (op == OpFunction && n >= 3) main_fn = entry && w[i+2] == entry;
        if (!main_fn) continue;
        if (op == OpLoopMerge || op == OpSwitch || op == OpUnreachable) return NULL;
        if (op == OpSelectionMerge) last = i;
        if (op == OpReturn) {
            if (i + n < nw && (w[i+n] & 65535) == OpFunctionEnd) { end = i; break; }
            if (!last || i != last + 9) return NULL;
            if (!start) start = last;
            exits++;
        }
        if (start && op == Barrier) {
            if (n != 4 || (barriers && w[i+1] != scope)) return NULL;
            scope = w[i+1];
            barriers++;
        }
    }
    if (!start || !end || !bt || !scope || !barriers || !exits) return NULL;
    int workgroup = 0;
    for (size_t i = 5; i < start; i += w[i] >> 16)
        if (w[i] == (4u<<16 | OpConstant) && w[i+2] == scope && w[i+3] == 2) workgroup = 1;
    if (!workgroup) return NULL;
    vec_t out = {0};
    uint32_t *defined_in = calloc(next, sizeof *defined_in);
    if (!defined_in || !put_n(&out, w, start)) goto fail;
    // Hoist lane indices and thresholds. Reject any other value that would
    // lose dominance at a merge, including a predicate loaded from memory.
    for (int emit = 0; emit <= 1; emit++) {
        uint32_t phase = 1, done = 0, merge = 0;
        for (size_t i = start, n; i <= end; i += n) {
            uint32_t op = w[i] & 65535;
            n = w[i] >> 16;
            if (op == OpSelectionMerge || op == Barrier || op == OpReturn) {
                if (emit && merge) {
                    uint32_t close[] = {2u<<16 | OpBranch, merge, 2u<<16 | OpLabel, merge};
                    if (!put_n(&out, close, 4)) goto fail;
                    merge = 0;
                }
                phase++;
                if (op == OpReturn) {
                    if (i != end) goto fail;
                    break;
                }
                if (op == Barrier) {
                    if (emit && !put_n(&out, w+i, n)) goto fail;
                    continue;
                }
                // SelectionMerge M; BranchConditional C R M; R: Return; M:
                if (end-i < 12 || n != 3 || w[i+3] != (4u<<16 | OpBranchConditional) ||
                    w[i+7] != (2u<<16 | OpLabel) || w[i+9] != (1u<<16 | OpReturn) ||
                    w[i+10] != (2u<<16 | OpLabel) || w[i+1] != w[i+6] ||
                    w[i+1] != w[i+11] || w[i+5] != w[i+8]) goto fail;
                // Both labels disappear. Decline modules with external uses.
                if (!emit) for (size_t j = 5; j < start; j += w[j] >> 16) {
                    uint32_t code = w[j] & 65535;
                    if (code != OpName && !is_annot(code) && code != OpBranch &&
                        code != OpBranchConditional && code != OpSelectionMerge) continue;
                    for (size_t k = 1; k < (w[j] >> 16); k++)
                        if (w[j+k] == w[i+8] || w[j+k] == w[i+11]) goto fail;
                }
                uint32_t cond = w[i+4];
                if (cond >= w[3] || defined_in[cond]) goto fail;
                if (emit && done) {
                    uint32_t both[] = {5u<<16 | LogicalOr, bt, next, done, cond};
                    if (!put_n(&out, both, 5)) goto fail;
                    done = next++;
                } else done = cond;
                n = 12;
                continue;
            }
            if (op == OpLabel || op == OpBranch || op == OpBranchConditional || op == OpPhi || op == OpFunctionCall) goto fail;
            int result = !no_result(op);
            int pure = op == OpBitcast || op == Mul || op == NotEqual || op == SignedGE;
            for (size_t k = result ? 3 : 1; k < n; k++) if (w[i+k] < w[3] && defined_in[w[i+k]]) {
                if (defined_in[w[i+k]] != phase) goto fail;
                pure = 0;
            }
            if (result) {
                if (n < 3 || w[i+2] >= w[3]) goto fail;
                defined_in[w[i+2]] = pure ? 0 : phase;
            }
            if (pure == emit) continue;
            if (emit && !merge) {
                merge = next++;
                uint32_t body = next++;
                uint32_t guard[] = {3u<<16 | OpSelectionMerge, merge, 0, 4u<<16 | OpBranchConditional, done, merge, body, 2u<<16 | OpLabel, body};
                if (!put_n(&out, guard, 9)) goto fail;
            }
            if (!put_n(&out, w+i, n)) goto fail;
        }
    }
    if (!put_n(&out, w+end, nw-end)) goto fail;
    free(defined_in);
    out.w[3] = next;
    *out_nw = out.n;
    return out.w;
fail:
    free(defined_in);
    free(out.w);
    return NULL;
}

// A translated table of coefficients can contain thousands of single-store
// selections. Flatten only private scalar temporaries immediately read back.
// Keep the store for subsequent users. Neither arm has any observable access.
uint32_t *vka_spv_local_selects(const uint32_t *w, size_t nw, size_t *out_nw) {
    *out_nw = 0;
    if (nw < 25 || w[0] != 0x07230203 || !w[3] || w[3] > 0x3fffff) return NULL;
    uint32_t bound = w[3], next = bound;
    typedef struct { unsigned refs; unsigned char local, scalar, decorated; } info;
    info *id = calloc(bound, sizeof *id);
    if (!id) return NULL;
    vec_t out = {0};
    size_t from = 0;
    for (size_t i = 5, n; i < nw; i += n) {
        n = w[i] >> 16;
        unsigned op = w[i] & 65535;
        if (!n || n > nw-i || op == OpPhi || op == 74 /* OpGroupDecorate */) goto fail;
        // Count definitions too. A coincident literal can only prevent a fold.
        for (size_t j = 1; j < n; j++)
            if (w[i+j] < bound) id[w[i+j]].refs++;
        if (op == OpVariable && n >= 4 && w[i+3] == 7 && w[i+2] < bound) id[w[i+2]].local = 1;
        if ((op == OpTypeFloat || op == OpTypeInt) && n >= 3 && w[i+1] < bound) id[w[i+1]].scalar = 1;
        if (op == OpDecorate && n >= 3 && w[i+1] < bound) id[w[i+1]].decorated = 1;
    }
    for (size_t i = 5; i + 20 <= nw; i += w[i] >> 16) {
        const uint32_t *p = w+i;
        if (p[0] != (3u<<16 | OpSelectionMerge) || p[2] ||
            p[3] != (4u<<16 | OpBranchConditional) || p[6] != p[1] ||
            p[7] != (2u<<16 | OpLabel) || p[8] != p[5] ||
            p[9] != (3u<<16 | OpStore) || p[12] != (2u<<16 | OpBranch) || p[13] != p[1] ||
            p[14] != (2u<<16 | OpLabel) || p[15] != p[1] ||
            p[16] != (4u<<16 | OpLoad) || p[19] != p[10]) continue;
        uint32_t var = p[10], type = p[17];
        if (p[1] >= bound || p[5] >= bound || var >= bound || type >= bound ||
            id[p[1]].refs != 4 || id[p[5]].refs != 2 || !id[var].local ||
            id[var].decorated || !id[type].scalar || next >= 0x3fffff) continue;
        uint32_t repl[] = {4u<<16 | OpLoad, type, next, var,
                           6u<<16 | OpSelect, type, p[18], p[4], p[11], next,
                           3u<<16 | OpStore, var, p[18]};
        if (!put_n(&out, w+from, i-from) || !put_n(&out, repl, 13)) goto fail;
        next++;
        from = i+20;
    }
    if (!from || !put_n(&out, w+from, nw-from)) goto fail;
    out.w[3] = next;
    *out_nw = out.n;
    free(id);
    return out.w;
fail:
    free(id); free(out.w); return NULL;
}

// vka_spv_tbuf_skip: texel buffers whose view starts before the game's buffer. NVN puts a buffer texture at any multiple of its texel; a device may take a VkBufferView only at
// multiples of its own alignment (Qualcomm's driver on the Adreno 740: 64 bytes, no single-texel offsets), so the replay starts the view at the aligned offset below and the
// shader leaves out the elements in between. Their count is per binding and changes with every draw, so it comes from a uniform block the replay binds at set 0 binding
// `binding`: uvec4 skip[16], the word of buffer binding b at b % 64. Each fetch, read, write and texel pointer of a non-arrayed set 0 variable of a Buffer image reads element
// x + skip; an x that wraps (a game's -1 for "none") stays out of range, as it was. A size query leaves the skipped elements out. An array of texel buffers is not touched.
// Returns the accesses rewritten (0: none, *out NULL; else *out is malloc'd, *out_nw words), -1 with err when an access has a form it does not know
int vka_spv_tbuf_skip(const uint32_t *w, size_t nw, uint32_t binding, uint32_t **out, size_t *out_nw, char *err, size_t errn) {
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
#define INS(...) do { const uint32_t x_[] = {__VA_ARGS__}; if (!put_n(&o, x_, sizeof x_ / 4)) FAIL("out of memory"); } while (0)
#define OP(n, op) ((uint32_t)(n) << 16 | (op))
    enum { TArray = 28, ISub = 130, ULessThan = 176, DimBuffer = 5, DecBlock = 2, SLOTS = 64 };
    enum { IMG = 1, SIMG = 2, PTR = 4 };   // kind[id]: a Buffer image (its type, or a loaded one), a sampled image of one, a pointer to either (its type, or a variable)
    *out = NULL;
    if (nw < 5 || w[0] != 0x07230203) { snprintf(err, errn, "not SPIR-V"); return -1; }
    uint32_t bound = w[3], nb = bound; vec_t o = {0}; int found = 0, vars = 0;
    uint8_t *kind = calloc(bound, 1), *slot = calloc(bound, 1), *set0 = calloc(bound, 1), *has = calloc(bound, 1); uint32_t *rt = calloc(bound, 4);   // rt[id]: its result type
    if (!kind || !slot || !set0 || !has || !rt) FAIL("out of memory");
    uint32_t t_u32 = 0, t_i32 = 0, t_v4u = 0, t_bool = 0; size_t first_fn = nw, first_annot = nw;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (is_annot(op) && first_annot == nw) first_annot = i;
        if (op == OpFunction && first_fn == nw) first_fn = i;
        if (op == OpDecorate && len >= 4 && in[1] < bound) {
            if (in[2] == DecDescriptorSet) set0[in[1]] = in[3] == 0;
            else if (in[2] == DecBinding) { slot[in[1]] = (uint8_t)(in[3] % SLOTS); has[in[1]] = 1; }
        }
        else if (op == OpTypeBool) t_bool = in[1];
        else if (op == OpTypeInt && len >= 4 && in[2] == 32) { if (in[3]) t_i32 = in[1]; else t_u32 = in[1]; }
        else if (op == OpTypeVector && len >= 4 && in[3] == 4 && t_u32 && in[2] == t_u32) t_v4u = in[1];
        else if (op == OpTypeImage && len >= 9 && in[1] < bound && in[3] == DimBuffer) kind[in[1]] = IMG;
        else if (op == OpTypeSampledImage && len >= 3 && in[1] < bound && in[2] < bound && kind[in[2]] == IMG) kind[in[1]] = SIMG;
        else if (op == OpTypePointer && len >= 4 && in[2] == SCUniformConstant && in[1] < bound && in[3] < bound && kind[in[3]]) kind[in[1]] = kind[in[3]] | PTR;
        else if (op == OpVariable && i < first_fn && len >= 4 && in[1] < bound && in[2] < bound && (kind[in[1]] & PTR) && set0[in[2]] && has[in[2]]) { kind[in[2]] = kind[in[1]]; vars++; }
        if (len >= 3 && in[1] < bound && in[2] < bound && (i >= first_fn ? !no_result(op) : op == OpUndef || (op >= OpConstantTrue && op <= OpSpecConstantOp))) rt[in[2]] = in[1];
        i += len;
    }
    if (!vars || first_fn == nw) goto none;
    if (!t_u32 && !t_i32) FAIL("no 32-bit integer type");
    if (first_annot > first_fn) FAIL("no decorations");
    uint32_t mk_u32 = t_u32 ? 0 : nb++; if (mk_u32) t_u32 = mk_u32;
    uint32_t mk_v4u = t_v4u ? 0 : nb++, mk_bool = t_bool ? 0 : nb++; if (mk_v4u) t_v4u = mk_v4u; if (mk_bool) t_bool = mk_bool;
    uint32_t n16 = nb++, none = nb++, arr = nb++, st = nb++, pst = nb++, pu = nb++, var = nb++, c0 = nb; nb += SLOTS / 4;   // c0 + n: the constant n
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; const uint32_t *in = w + i;
        if (i == first_annot) INS(OP(4, OpDecorate), arr, DecArrayStride, 16, OP(3, OpDecorate), st, DecBlock, OP(5, OpMemberDecorate), st, 0, DecOffset, 0,
                                  OP(4, OpDecorate), var, DecDescriptorSet, 0, OP(4, OpDecorate), var, DecBinding, binding);
        if (i == first_fn) {
            if (mk_u32) INS(OP(4, OpTypeInt), t_u32, 32, 0);
            if (mk_v4u) INS(OP(4, OpTypeVector), t_v4u, t_u32, 4);
            if (mk_bool) INS(OP(2, OpTypeBool), t_bool);
            for (uint32_t k = 0; k < SLOTS / 4; k++) INS(OP(4, OpConstant), t_u32, c0 + k, k);
            INS(OP(4, OpConstant), t_u32, n16, SLOTS / 4, OP(4, OpConstant), t_u32, none, ~0u, OP(4, TArray), arr, t_v4u, n16, OP(3, OpTypeStruct), st, arr,
                OP(4, OpTypePointer), pst, SCUniform, st, OP(4, OpTypePointer), pu, SCUniform, t_u32, OP(4, OpVariable), pst, var, SCUniform);
        }
        if (op == OpEntryPoint && w[1] >= 0x10400) {   // from SPIR-V 1.4 an entry point lists every global variable it uses
            size_t at = o.n; if (!put_n(&o, in, len) || !put(&o, var)) FAIL("out of memory");
            o.w[at] = OP(len + 1, OpEntryPoint); i += len; continue;
        }
        if (i < first_fn) { if (!put_n(&o, in, len)) FAIL("out of memory"); i += len; continue; }
        #define K(k) (len > (uint32_t)(k) && in[k] < bound ? kind[in[k]] : 0)
        #define SKIP_OF(s, d) do { uint32_t p_ = nb++; INS(OP(7, OpAccessChain), pu, p_, var, c0, c0 + (uint32_t)(s) / 4, c0 + (uint32_t)(s) % 4, OP(4, OpLoad), t_u32, d, p_); } while (0)
        int img = op == OpImageFetch || op == OpImageRead ? 3 : op == OpImageWrite ? 1 : op == OpImageTexelPointer ? 3 : 0;   // the operand that names the image; its coordinate is the next
        if (img && K(img)) {
            uint32_t v = in[img], x = len > (uint32_t)img + 1 ? in[img + 1] : 0;
            if (kind[v] != (op == OpImageTexelPointer ? IMG | PTR : IMG)) FAIL("opcode %u on a texel buffer of another kind (id %u)", op, v);
            if (!x || x >= bound || !rt[x] || (rt[x] != t_u32 && rt[x] != t_i32)) FAIL("opcode %u: a texel buffer's coordinate (id %u) is no 32-bit integer", op, x);
            uint32_t d = nb++, sum = nb++, wrap = nb++, at = nb++;
            SKIP_OF(slot[v], d);
            INS(OP(5, OpIAdd), t_u32, sum, x, d, OP(5, ULessThan), t_bool, wrap, sum, d, OP(6, OpSelect), t_u32, at, wrap, none, sum);
            size_t p = o.n; if (!put_n(&o, in, len)) FAIL("out of memory");
            o.w[p + (size_t)img + 1] = at; found++; i += len; continue;
        }
        if (op == OpImageQuerySize && K(3)) {
            uint32_t d = nb++, all = nb++;
            if (kind[in[3]] != IMG || (in[1] != t_u32 && in[1] != t_i32)) FAIL("a texel buffer's size (id %u) is no 32-bit integer", in[2]);
            SKIP_OF(slot[in[3]], d);
            INS(OP(4, OpImageQuerySize), in[1], all, in[3], OP(5, ISub), in[1], in[2], all, d);
            found++; i += len; continue;
        }
        if ((op == OpLoad || op == OpCopyObject || op == OpImage) && len >= 4 && K(3)) {   // a loaded image, a copy of it or of the pointer, the image of a sampled one
            uint8_t k = kind[in[3]];
            if (op == OpLoad ? !(k & PTR) : op == OpImage && k != SIMG) FAIL("opcode %u on a texel buffer of another kind (id %u)", op, in[3]);
            kind[in[2]] = op == OpLoad ? k & ~PTR : op == OpImage ? IMG : k; slot[in[2]] = slot[in[3]];
        }
        else if (op != OpVariable && op != OpFunction && op != OpLabel) for (uint32_t k = 1; k < len; k++)
            if (K(k) && !(k == 1 && !no_result(op)) && !pf_lit(op, k) && !(op == OpImageWrite && k >= 4)) FAIL("opcode %u uses a texel buffer (id %u)", op, in[k]);
        #undef K
        #undef SKIP_OF
        if (!put_n(&o, in, len)) FAIL("out of memory");
        i += len;
    }
    o.w[3] = nb;
    if (!found) goto none;
    free(kind); free(slot); free(set0); free(has); free(rt);
    *out = o.w; *out_nw = o.n; return found;
none:
    free(kind); free(slot); free(set0); free(has); free(rt); free(o.w);
    return 0;
fail:
    free(kind); free(slot); free(set0); free(has); free(rt); free(o.w);
    return -1;
#undef OP
#undef INS
#undef FAIL
}

// Follow the low word of an eight-byte uniform handle to a sampled pool index
// (vk_android_spv.py:ubo_handle_tables). The shader may also read that table
// directly or combine the handle with a separate sampler. A fixed field in the
// same buffer means it could be a material block, so leave it to GPU feedback.
uint64_t vka_spv_handle_tables(const uint32_t *w, size_t nw, uint32_t pool_set, uint32_t pool_binding) {
    enum { Constant = 43, Shr = 194, Shl = 196, Or = 197, And = 199 };
    if (nw < 5 || !w[3] || w[3] > 1u << 22) return 0;
    uint32_t bound = w[3];
    typedef struct {
        uint32_t set, binding, value, word, row, col, source, index;
        int fixed, table;
    } info;
    info *ids = calloc(bound, sizeof *ids);
    if (!ids) return 0;
    uint64_t tables = 0;
    for (size_t i = 5, n; i < nw; i += n) {
        const uint32_t *p = w + i;
        n = *p >> 16;
        if (!n || n > nw - i) goto done;
        unsigned op = *p & 65535;
        if (op == OpDecorate && n == 4 && p[1] < bound) {
            if (p[2] == DecDescriptorSet) ids[p[1]].set = p[3] + 1;
            if (p[2] == DecBinding) ids[p[1]].binding = p[3] + 1;
        }
        if (n < 4 || p[2] >= bound) continue;
        info *dst = &ids[p[2]];
        if (op == Constant && n == 4) { dst->value = p[3]; dst->fixed = 1; continue; }
        if (p[3] >= bound) continue;
        info *a = &ids[p[3]];
        if (op == OpLoad || op == OpBitcast) dst->source = a->source;
        if (n < 5 || p[4] >= bound) continue;
        info *b = &ids[p[4]];
        if (op == Shl && b->value == 1) dst->word = p[2];
        if (op == Shr && b->value == 2) dst->row = a->word;
        if (op == And && b->value == 3) dst->col = a->word;
        if (op == Or) dst->source = a->source;
        if (op == And && b->value == 0xfffff) dst->index = a->source;
        if (op != OpAccessChain && op != OpInBoundsAccessChain) continue;
        if (a->set == 1) {
            if (n != 7 || p[5] >= bound || p[6] >= bound || ids[p[5]].fixed || ids[p[6]].fixed) a->fixed = 1;
            else if (ids[p[5]].row && ids[p[5]].row == ids[p[6]].col) dst->source = p[3];
        }
        if (a->set == pool_set + 1 && a->binding == pool_binding + 1 && b->index) ids[b->index].table = 1;
    }
    for (uint32_t i = 1; i < bound; i++) {
        const info *b = &ids[i];
        if (b->table && !b->fixed && b->binding && b->binding <= 64) tables |= UINT64_C(1) << (b->binding - 1);
    }
done:
    free(ids);
    return tables;
}

uint32_t vka_spv_vec4_outputs(const uint32_t *w, size_t nw) {
    spvmod_t m;
    uint32_t mask = 0;
    if (smod_open(&m, w, nw)) {
        uint8_t sig[32];
        smod_io(&m, SCOutput, sig);
        for (unsigned j = 0; j < 16; j++) if (sig[j] == 0x14) mask |= 1u << j;
    }
    smod_close(&m);
    return mask;
}

// Indexed attributes are emitted as one vec4[16] at Location 0. Library
// reflection lists only its base, and integer fetch retyping needs a separate
// Input variable for each location. Keep indexing in a private copy populated
// at entry, so the existing per-location bitcasts precede any dynamic read.
uint32_t *vka_spv_input_bank(const uint32_t *w, size_t nw, size_t *out_nw, uint32_t *mask, uint32_t active) {
    enum { OpTypeArray = 28, Count = 16, OpLine = 8, OpNoLine = 317 };
    if (nw < 5 || w[0] != 0x07230203 || w[1] >= 0x10400 || w[3] > 0x3fffff - (2 * Count + 6)) return NULL;
    uint32_t f = 0, v = 0, a = 0, ptr = 0, id = 0, entry = 0, len_id = 0, pv = 0;
    size_t fn = 0, ep = 0;
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        const uint32_t *p = w + i;
        unsigned n = *p >> 16, op = *p & 65535;
        if (!n || n > nw - i) return NULL;
        if (op == OpEntryPoint && n >= 5) {
            if (entry || (p[1] != 0 && p[1] != 4)) return NULL;
            ep = i; entry = p[2];
        }
        if (op == OpTypeFloat && n == 3 && p[2] == 32) f = p[1];
        if (op == OpTypeVector && n == 4 && p[2] == f && p[3] == 4) v = p[1];
        if (!ptr && op == OpTypeArray && n == 4 && p[2] == v) { a = p[1]; len_id = p[3]; }
        if (op == OpTypePointer && n == 4 && p[2] == SCInput) {
            if (p[3] == v) pv = p[1];
            if (p[3] == a) ptr = p[1];
        }
        if (op == OpVariable && n == 4 && p[1] == ptr && p[3] == SCInput) id = p[2];
        if (op == OpFunction) { fn = i; break; }
    }
    if (!id || !fn || !entry || !f || !v || !a) return NULL;
    size_t loc = 0, arg = ep + 3;
    int count = 0;
    for (size_t i = 5; i < fn; i += w[i] >> 16) {
        const uint32_t *p = w + i;
        if (*p == (4u << 16 | OpConstant) && p[2] == len_id && p[3] == Count) count = 1;
        if ((*p & 65535) == OpDecorate && (*p >> 16) >= 3 && p[1] == id) {
            if (*p != (4u << 16 | OpDecorate) || p[2] != DecLocation || p[3]) return NULL;
            loc = i;
        }
    }
    if (!count || !loc) return NULL;
    size_t end = ep + (w[ep] >> 16);
    while (arg < end && !memchr(w + arg++, 0, sizeof *w)) {}
    while (arg < end && w[arg] != id) arg++;
    if (arg == end) return NULL;
    *mask = 0xffff;
    active &= *mask;
    if (!active) return NULL;
    vec_t out = {0};
    uint32_t next = w[3], vars = next, loads = vars + Count;
    next += 2 * Count;
    uint32_t pa = next++, pf = next++, priv_v = next++, assembled = next++, zero = next++;
    // A chain can select a vector and a second chain then a component.
    // Both results must point into the private array.
    uint8_t *depth = calloc(w[3], 1);
    if (!depth || id >= w[3]) { free(depth); return NULL; }
    depth[id] = 1;
    int init = 0, main_fn = 0;
#define BANK_COPY(p,n) do { if (!put_n(&out, (p), (n))) goto fail; } while (0)
#define BANK_EMIT(...) do { uint32_t x[] = {__VA_ARGS__}; BANK_COPY(x, sizeof x / sizeof *x); } while (0)
    BANK_COPY(w, 5);
    for (size_t i = 5; i < nw; i += w[i] >> 16) {
        const uint32_t *p = w + i;
        unsigned n = *p >> 16, op = *p & 65535;
        if (!n || n > nw - i) goto fail;
        if (init == 1 && op != OpVariable && op != OpLine && op != OpNoLine) {
            for (unsigned j = 0; j < Count; j++) if (active >> j & 1) BANK_EMIT(4u << 16 | OpLoad, v, loads+j, vars+j);
            BANK_EMIT((3u+Count) << 16 | OpCompositeConstruct, a, assembled);
            for (unsigned j = 0; j < Count; j++) BANK_EMIT(active >> j & 1 ? loads+j : zero);
            BANK_EMIT(3u << 16 | OpStore, id, assembled);
            init = 2;
        }
        if (op == OpFunction && n == 5) main_fn = p[2] == entry;
        if (op == OpLabel && main_fn && !init) init = 1;
        if (i == ep) {
            BANK_EMIT(*p + ((__builtin_popcount(active & 0xffff)-1u) << 16));
            BANK_COPY(p+1, arg-i-1);
            for (unsigned j = 0; j < Count; j++) if (active >> j & 1) BANK_EMIT(vars+j);
            BANK_COPY(w+arg+1, end-arg-1);
        } else if (i == loc) {
            for (unsigned j = 0; j < Count; j++) if (active >> j & 1) BANK_EMIT(4u << 16 | OpDecorate, vars+j, DecLocation, j);
        } else if (op == OpVariable && n == 4 && p[2] == id) {
            continue;
        } else if (i == fn) {
            if (active != 0xffff) BANK_EMIT(3u << 16 | OpConstantNullL, v, zero);   // OpConstantNull for absent varyings
            if (!pv) { pv = next++; BANK_EMIT(4u << 16 | OpTypePointer, pv, SCInput, v); }
            BANK_EMIT(4u << 16 | OpTypePointer, pa, SCPrivate, a, 4u << 16 | OpTypePointer, pf, SCPrivate, f,
                      4u << 16 | OpTypePointer, priv_v, SCPrivate, v, 4u << 16 | OpVariable, pa, id, SCPrivate);
            for (unsigned j = 0; j < Count; j++) if (active >> j & 1) BANK_EMIT(4u << 16 | OpVariable, pv, vars+j, SCInput);
            BANK_COPY(p, n);
        } else if ((op == OpAccessChain || op == OpInBoundsAccessChain || op == OpCopyObject)
                   && n >= 4 && p[3] < w[3] && depth[p[3]]) {
            unsigned level = depth[p[3]] + n - 4;
            if (level > 3 || p[2] >= w[3]) goto fail;
            depth[p[2]] = (uint8_t)level;
            BANK_EMIT(*p, level == 1 ? pa : level == 2 ? priv_v : pf);
            BANK_COPY(p+2, n-2);
        } else BANK_COPY(p, n);
    }
#undef BANK_COPY
#undef BANK_EMIT
    if (init != 2) goto fail;
    free(depth);
    out.w[3] = next; *out_nw = out.n;
    return out.w;
fail:
    free(depth);
    free(out.w); return NULL;
}

// vka_spv_cbuf_load: a vertex shader's reads of uniform blocks at constant rows, made reads the driver cannot do ahead of the shader.
//
// Adreno renders in tiles: a binning pass runs a position-only program of each vertex shader to find the tiles a primitive touches, then the rendering pass runs the whole one.
// Qualcomm's driver preloads the uniform rows whose index it knows into constant registers, and before 512.800 (seen on 512.676, Adreno 740) some of them are wrong in the
// binning program: a scalar that every vertex reads alike is 0 for part of a draw's vertices. A position made from it (Unreal finds the object's matrix with a stride it reads
// from the Scene block) then leaves the view or collapses, the tiles skip the draw, and the frame loses it, whole or in part, often differently each frame. The same draw is
// right in a pass of its own (not binned) and with a pixel shader that reads no varying (no binning program of its own).
//
// The row index gets gl_BaseInstance >> 31 added: 0 for every draw, but not known to the compiler, so the row is loaded in the shader. The compiler does know that it is the same
// for the whole draw, so what is computed from constants alone stays out of the vertices' work (gl_VertexIndex >> 31, the fallback for a module without the DrawParameters
// capability, is as right and costs more). A vec4 row is loaded once in a block and its components taken from that: one load for each component costs time too.
// Only blocks (not storage buffers), only arrays in them, only constant indices; the rest is left alone
enum { BIVertexIndex = 42, BIBaseInstance = 4425, CapDrawParameters = 4427, OpCapabilityL = 17, OpCompositeExtractL = 81, OpShiftRightArithmetic = 195, OpLineL = 8, OpNoLineL = 317 };
typedef struct { spvmod_t m; uint8_t *storage; size_t *at; } cbufmod_t;   // storage: a struct decorated BufferBlock; at: a struct type's instruction
static uint32_t cbuf_row(const cbufmod_t *c, const uint32_t *p) {   // an access chain to a constant element of an array in a uniform block: the element's type, else 0
    const spvmod_t *m = &c->m; uint32_t op = p[0] & 0xffff, len = p[0] >> 16;
    if ((op != OpAccessChain && op != OpInBoundsAccessChain) || len < 6 || p[3] >= m->bound || p[4] >= m->bound || p[5] >= m->bound) return 0;
    uint32_t v = p[3], pt = m->a1[v];
    if (m->op[v] != OpVariable || m->a2[v] != SCUniform || pt >= m->bound || m->op[pt] != OpTypePointer) return 0;
    uint32_t s = m->a2[pt];
    if (s >= m->bound || m->op[s] != OpTypeStruct || c->storage[s] || m->op[p[4]] != OpConstant || m->op[p[5]] != OpConstant) return 0;
    uint32_t k = m->a2[p[4]], n = (m->w[c->at[s]] >> 16) - 2, it = m->a1[p[5]];
    if (k >= n || it >= m->bound || m->op[it] != OpTypeInt || m->a1[it] != 32) return 0;
    uint32_t t = m->w[c->at[s] + 2 + k];
    return t < m->bound && m->op[t] == OpTypeArrayL ? m->a1[t] : 0;
}
// The chains whose loads can come out of a row loaded whole: to a vec4 of floats, or to one component of it, and only loaded. vec[chain] = its instruction, else 0; returns the vec4 type
static uint32_t cbuf_vectors(const cbufmod_t *c, size_t first_fn, uint32_t *vec) {
    const spvmod_t *m = &c->m; const uint32_t *w = m->w; uint32_t t4 = 0;
    for (size_t i = first_fn; i < m->n; i += w[i] >> 16) {
        const uint32_t *p = w + i; uint32_t len = p[0] >> 16, t = cbuf_row(c, p);
        if (!t || len > 7 || p[2] >= m->bound || smod_sig(m, t) != (1u << 4 | 4)) continue;
        if (len == 6 || (p[6] < m->bound && m->op[p[6]] == OpConstant && m->a2[p[6]] < 4)) { vec[p[2]] = (uint32_t)i; t4 = t; }
    }
    for (size_t i = 5; i < m->n; i += w[i] >> 16) {   // named, decorated or used by something else (or a literal that looks like it): left out
        const uint32_t *p = w + i; uint32_t op = p[0] & 0xffff, len = p[0] >> 16;
        if ((op >= OpTypeVoid && op < OpTypeForwardPointer) || op == OpLoad || op == OpConstant) continue;
        for (uint32_t j = i >= first_fn && !no_result(op) ? 3 : 1; j < len; j++) if (p[j] < m->bound) vec[p[j]] = 0;
    }
    return t4;
}
uint32_t *vka_spv_cbuf_load(const uint32_t *w, size_t nw, size_t *out_nw, int *reads, char *err, size_t errn) {
#undef FAIL
#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto fail; } while (0)
#define ADD(...) do { const uint32_t x_[] = {__VA_ARGS__}; if (!put_n(&o, x_, sizeof x_ / 4)) FAIL("out of memory"); } while (0)
    cbufmod_t c = {0}; vec_t o = {0}, have = {0}; uint32_t *vec = NULL;   // have: the rows loaded in this block (variable, member, row, value)
    *reads = 0; *out_nw = 0; if (errn) err[0] = 0;
    if (!smod_open(&c.m, w, nw)) FAIL("not SPIR-V");
    const spvmod_t *m = &c.m;
    if (!(c.storage = calloc(m->bound, 1)) || !(c.at = calloc(m->bound, sizeof *c.at)) || !(vec = calloc(m->bound, 4))) FAIL("out of memory");
    int model = -1, entries = 0, todo = 0, params = 0; uint32_t vid = 0, bid = 0, ti = 0; size_t first_type = 0, first_fn = 0;
    for (size_t i = 5, len; i < nw; i += len) {
        uint32_t op = w[i] & 0xffff; len = w[i] >> 16;
        if (!len || i + len > nw) FAIL("bad instruction at word %zu", i);
        if (op == OpEntryPoint && len >= 3) { entries++; model = (int)w[i + 1]; }
        else if (op == OpCapabilityL && w[i + 1] == CapDrawParameters) params = 1;
        else if (op == OpDecorate && len >= 3 && w[i + 1] < m->bound) {
            if (w[i + 2] == DecBufferBlock) c.storage[w[i + 1]] = 1;
            else if (len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BIVertexIndex) vid = w[i + 1];
            else if (len >= 4 && w[i + 2] == DecBuiltIn && w[i + 3] == BIBaseInstance) bid = w[i + 1];
        } else if (op == OpTypeStruct && w[i + 1] < m->bound) c.at[w[i + 1]] = i;
        if (op >= OpTypeVoid && op < OpTypeForwardPointer && !first_type) first_type = i;
        if (op == OpFunction && !first_fn) first_fn = i;
        if (first_fn && cbuf_row(&c, w + i)) { todo++; if (!ti) ti = m->a1[w[i + 5]]; }
    }
    if (model != 0 || entries != 1 || !todo) goto fail;   // not one vertex entry point, or nothing to do: no reason in err
    uint32_t nid = m->bound, bi = params ? BIBaseInstance : BIVertexIndex, src = params ? bid : vid, declare = !src, tv = ti, ptr = 0, ptr4 = 0, c31;
    if (declare) { src = nid++; for (uint32_t t = 0; t < m->bound && !ptr; t++) if (m->op[t] == OpTypePointer && m->a1[t] == SCInput && m->a2[t] == ti) ptr = t; }
    else {
        uint32_t pt = m->op[src] == OpVariable && m->a2[src] == SCInput ? m->a1[src] : 0;
        tv = pt < m->bound && m->op[pt] == OpTypePointer ? m->a2[pt] : 0;
        if (tv >= m->bound || m->op[tv] != OpTypeInt || m->a1[tv] != 32) FAIL("built-in %u is not a 32-bit integer input", bi);
    }
    c31 = nid++;
    uint32_t t4 = cbuf_vectors(&c, first_fn, vec);
    for (uint32_t t = 0; t < m->bound && t4 && !ptr4; t++) if (m->op[t] == OpTypePointer && m->a1[t] == SCUniform && m->a2[t] == t4) ptr4 = t;
    uint32_t zero = 0; int entry_block = 0;   // the function's zero; 1 = in its first block, before the first instruction that is not a variable
    if (!put_n(&o, w, 5)) FAIL("out of memory");
    for (size_t i = 5, len; i < nw; i += len) {
        const uint32_t *p = w + i; uint32_t op = p[0] & 0xffff; len = p[0] >> 16;
        if (declare && i == first_type) ADD(4u << 16 | OpDecorate, src, DecBuiltIn, bi);
        if (i == first_fn) {
            if (declare) { if (!ptr) { ptr = nid++; ADD(4u << 16 | OpTypePointer, ptr, SCInput, ti); } ADD(4u << 16 | OpVariable, ptr, src, SCInput); }
            ADD(4u << 16 | OpConstant, tv, c31, 31);
            if (t4 && !ptr4) { ptr4 = nid++; ADD(4u << 16 | OpTypePointer, ptr4, SCUniform, t4); }
        }
        if (op == OpEntryPoint && declare) {   // the interface gets the built-in
            size_t at = o.n; if (!put_n(&o, p, len) || !put(&o, src)) FAIL("out of memory");
            o.w[at] = (uint32_t)(len + 1) << 16 | OpEntryPoint; continue;
        }
        if (op == OpFunction) {
            zero = 0; entry_block = 0;
            for (size_t j = i; j < nw && (w[j] & 0xffff) != OpFunctionEnd; j += w[j] >> 16) if (cbuf_row(&c, w + j)) { zero = nid++; break; }
        } else if (op == OpLabel) { have.n = 0; if (zero && !entry_block) { entry_block = 1; if (!put_n(&o, p, len)) FAIL("out of memory"); continue; } }
        if (entry_block == 1 && op != OpVariable && op != OpLineL && op != OpNoLineL) {
            uint32_t v = nid++; entry_block = 2;
            ADD(4u << 16 | OpLoad, tv, v, src, 5u << 16 | OpShiftRightArithmetic, tv, zero, v, c31);
        }
        if (i > first_fn && op == OpLoad && p[3] < m->bound && vec[p[3]]) {   // out of the row, loaded here when the block has not yet
            const uint32_t *q = w + vec[p[3]]; size_t j = 0;
            while (j < have.n && (have.w[j] != q[3] || have.w[j + 1] != q[4] || have.w[j + 2] != q[5])) j += 4;
            if (j == have.n) {
                uint32_t row = nid++, at = nid++, val = nid++;
                ADD(5u << 16 | OpIAdd, m->a1[q[5]], row, q[5], zero, 6u << 16 | OpAccessChain, ptr4, at, q[3], q[4], row, 4u << 16 | OpLoad, t4, val, at);
                if (!put_n(&have, (uint32_t[]){q[3], q[4], q[5], val}, 4)) FAIL("out of memory");
            }
            if (q[0] >> 16 == 6) ADD(4u << 16 | OpCopyObject, t4, p[2], have.w[j + 3]); else ADD(5u << 16 | OpCompositeExtractL, p[1], p[2], have.w[j + 3], m->a2[q[6]]);
            continue;
        }
        if (i > first_fn && cbuf_row(&c, p)) {
            ++*reads; if (vec[p[2]]) continue;   // its loads take the row's value
            uint32_t row = nid++; ADD(5u << 16 | OpIAdd, m->a1[p[5]], row, p[5], zero);
            size_t at = o.n; if (!put_n(&o, p, len)) FAIL("out of memory");
            o.w[at + 5] = row; continue;
        }
        if (!put_n(&o, p, len)) FAIL("out of memory");
    }
    o.w[3] = nid; *out_nw = o.n;
    smod_close(&c.m); free(c.storage); free(c.at); free(vec); free(have.w); return o.w;
fail:
    smod_close(&c.m); free(c.storage); free(c.at); free(vec); free(have.w); free(o.w); return NULL;
#undef ADD
#undef FAIL
}
