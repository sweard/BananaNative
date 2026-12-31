// FG2 Instant sends the source before inference, then predicts half a frame
// ahead. The ordinary ordering described below applies to all other paths.
// Frame generation in the present (Lossless Scaling's LSFG, ported from Eden in dm/gfx/vk_android/lsfg, GPL-3.0-or-later): the present thread hands each game frame here
// before it presents it (vka_fg_frame, one call in vka_present.c present_main). The frame's picture (the window texture's crop) is copied into the chain's input, the shared
// passes run, and the generated frames between the previous game frame and this one are written to images of their own, which the present shows before the game frame,
// each held for an equal share of the game's measured frame interval (display timing). The work is one command buffer per game frame on the replay's queue: it waits for the
// frame's own timeline value as the present does, and the presents after it read the outputs in queue order behind a full barrier. Off by default; the user's own
// Lossless.dll (the launcher finds it and passes DM_LSFG_DLL) is read once. Without NX_LSFG (a build without the GPL folder) LSFG reports "not in this build".
// Settings: DM_LSFG=1, DM_LSFG_MULT=2..4, DM_LSFG_TARGET=0|fps, DM_LSFG_FLOW=0 (auto: the optical flow at the game's own resolution) or 25..100 (%), changed while running by
// nxhost_framegen_set (the launcher's in-game settings); DM_LSFG_QUALITY=1 the LSFG 3.1 quality shader set instead of performance (nxhost_framegen_quality)
// The motion-vector engine (vka_fgmv.c; DM_FG_ENGINE=mv or the launcher's Native FG on a game with the fg_mv row) takes the chain's place: mv_frame below, with its own
// command slots and its own pacer (vka_fgnpace.h, MIT), at one generated frame a game frame and the fixed rate, without the DLL and outside NX_LSFG, so a build without LSFG
// has it too (the DM_LSFG_MULT/TARGET settings are LSFG's: Native FG on a game without the row runs LSFG with them, where the build has LSFG)
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_fgpost.h"
#include "vka_fgtime.h"
#include "vka_fgnpace.h"
#include "vk_android.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
VkImage vka_fgmv_direct(uint64_t count, unsigned fk, const vka_fgui_frame *u, int use_pre, uint32_t cw, uint32_t ch);   // vka_fgmv.c: the engine's input read in place (no copy)
#ifdef NX_LSFG
#include "vka_vela.h"
#include "game_profile.h"
#include "vka_fg_pace.h"
#include "lsfg/lsfg.h"
#endif

static _Atomic int g_on = -1, g_mult = 2, g_target, g_flow = 75, g_quality, g_state;   // g_state: 0 off, 1 generating, 2 on and not generating, -1 unavailable
static char g_reason[256] = "off";
static pthread_mutex_t g_rmu = PTHREAD_MUTEX_INITIALIZER;
#define FB "Native FG is not available for this game: "   // the fallback's status (vka_fgprof_fallback)
int vka_fgmv_no_spv(void);   // vka_fgmv.c: Native FG picked, but its shaders are not in this build
// The status's start when LSFG (or nothing) is in Native FG's place: its shaders are not in this build, or the game has no fg_mv row; NULL otherwise
static const char *fb_text(void) { return vka_fgmv_no_spv() ? "Native FG is not available: its shaders are not in this build (vka_fgmv_spv.h, made by fgmv/spv.py): " : vka_fgprof_fallback() ? FB : NULL; }
static void reason(const char *fmt, const char *a) { pthread_mutex_lock(&g_rmu); snprintf(g_reason, sizeof g_reason, fmt, a); pthread_mutex_unlock(&g_rmu); }

static void settings_init(void) {
    int exp = -1;
    if (atomic_load(&g_on) != -1) return;
    const char *e;
    if ((e = getenv("DM_LSFG_MULT"))) atomic_store(&g_mult, atoi(e));
    if ((e = getenv("DM_LSFG_TARGET"))) atomic_store(&g_target, atoi(e));
    if ((e = getenv("DM_LSFG_FLOW"))) atomic_store(&g_flow, atoi(e));
    if ((e = getenv("DM_LSFG_QUALITY"))) atomic_store(&g_quality, atoi(e) != 0);
    e = getenv("DM_LSFG");
    atomic_compare_exchange_strong(&g_on, &exp, e && atoi(e) ? 1 : 0);
}

void nxhost_framegen_set(int on, int multiplier, int target_rate, int flow_pct) {
    atomic_store(&g_mult, multiplier < 2 ? 2 : multiplier > 4 ? 4 : multiplier);
    atomic_store(&g_target, target_rate < 0 ? 0 : target_rate);
    atomic_store(&g_flow, flow_pct <= 0 ? 0 : flow_pct < 25 ? 25 : flow_pct > 100 ? 100 : flow_pct);
    atomic_store(&g_on, on ? 1 : 0);
    VLOG("frame generation: %s, x%d, target %d fps, flow %d%%", on ? "on" : "off", atomic_load(&g_mult), atomic_load(&g_target), atomic_load(&g_flow));
}
void nxhost_framegen_quality(int quality) {
    settings_init();
    if (atomic_exchange(&g_quality, quality != 0) != (quality != 0)) VLOG("frame generation: LSFG 3.1 preference: %s shaders", quality ? "quality" : "performance");
}

int nxhost_framegen_status(char *buf, int n) {
    settings_init();
    int st = atomic_load(&g_state);
    if (buf && n > 0) { pthread_mutex_lock(&g_rmu); snprintf(buf, (size_t)n, "%s", g_reason); pthread_mutex_unlock(&g_rmu); }
    return st;
}

// Frame generation switched on (the launcher or DM_LSFG) and found available by its first frame (not: no engine in this build, LSFG's DLL missing or failed; g_state
// is 0 until then): vka_fgui.c takes no NDSR snapshot and SGSR keeps the window's alpha otherwise
int vka_fg_on(void) { settings_init(); return atomic_load(&g_on) > 0 && atomic_load(&g_state) > 0; }


// ---------- Both engines ----------

static double mono_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static vka_img *fg_image(VkExtent2D e, VkFormat format, VkImageUsageFlags usage, int i, VkImageView *view) {
    vka_img *im = calloc(1, sizeof *im);
    if (!im) return NULL;
    im->serial = 0xF6000000ull + (uint64_t)i; im->refs = 1; im->inited = 1; im->gpu_owned = 1;
    im->f = (vka_fmt){format, format, 0, 0, 4, 1, 1};
    im->d.target = NVN_TEXTURE_TARGET_2D; im->d.width = e.width; im->d.height = e.height; im->d.gob_order = vka_gob_order();
    im->usage = usage;
    im->aspect = VK_IMAGE_ASPECT_COLOR_BIT; im->w = e.width; im->h = e.height; im->depth = im->layers = im->levels = im->samples = 1;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = im->f.vk, .extent = {e.width, e.height, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = im->usage};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &im->img);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, im->img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &im->m.dm);   // its own allocation (vka_imem with no block; size 0: not in the image memory stats)
    if (!r) r = vk.vkBindImageMemory(V.dev, im->img, im->m.dm, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = im->img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = im->f.vk, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!r && view) r = vk.vkCreateImageView(V.dev, &vi, NULL, view);
    if (r) { VRED("frame generation: image %ux%u: %d", e.width, e.height, r); vka_tex_drop(im); return NULL; }
    return im;
}

static void fg_copy_unorm(VkCommandBuffer cb, VkImage source, VkImage dst, int cx, int cy, int cw, int ch, int init_raw) {
    if (init_raw) {
        VkImageMemoryBarrier init = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = dst, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &init);
    }
    VkImageCopy copy = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {cx, cy, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {(uint32_t)cw, (uint32_t)ch, 1}};
    vk.vkCmdCopyImage(cb, source, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
}

static VkFormat raw_unorm_twin(VkFormat f) {   // as vka_present.c's
    switch (f) {
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    default: return f;
    }
}
// The window texture's own format when it shares an image of another format (vka_tex.c same_shape; vka_present.c present_fmt presents it through a view in that format),
// else VK_FORMAT_UNDEFINED. Fire Emblem Fortune's Weave's RGBA8 window textures can lie over its A2B10G10R10 target's image when that image is still alive at their first
// use: a blit reads the image's format, the chain got the RGBA8 bits as 10:10:10:2, and every generated frame was blue/violet noise while the game's own frames were clean.
// DM_VK_FG_OWNFMT=0 (live) blits in the image's format as before (A/B)
static VkFormat own_fmt(const vka_img *im, int format, uint8_t *kind) {
    VkFormat own = raw_unorm_twin(im->f.vk); vka_fmt wf;
    if (!format || !VKA_ENV("DM_VK_FG_OWNFMT", 1) || !vka_fmt_of(format, &wf)) return VK_FORMAT_UNDEFINED;
    VkFormat w = raw_unorm_twin(wf.vk);
    if (w == own || !(vkfl_has(&im->fl, im->f.vk, w) || vkfl_has(&im->fl, im->f.vk, wf.vk))) return VK_FORMAT_UNDEFINED;
    if (kind) *kind = wf.kind;
    return w;
}
// The game's frame limit (hle_fpslock.c) and whether its speed follows its measured rate (sead_rate); weak: a host without them
int dm_movie_hz(void) __attribute__((weak));
int nxhost_fps_limit_get(void) __attribute__((weak)), nxhost_fps_decoupled(void) __attribute__((weak));

// ---------- LSFG (GPL-3.0-or-later code in lsfg/: only with NX_LSFG) ----------
// A failed wait does not retire the previous input. Keep the slot, its image
// and its pins intact so the next frame retries the same fence.
static int fg_slot_ready(VkFence fence) {
    while (!vka_hung()) {
        VkResult w = vk.vkWaitForFences(V.dev, 1, &fence, VK_TRUE, 100000000ull);
        if (w == VK_TIMEOUT) continue;
        if (w == VK_SUCCESS) return !vka_hung();
        if (w == VK_ERROR_DEVICE_LOST) vka_device_lost("a frame generation fence wait");
        else VRED_ONCE("frame generation fence wait failed (%d)", w);
        return 0;
    }
    return 0;
}

#ifdef NX_LSFG
enum { NFG = 3 };
static struct {
    int state;                         // 0 not tried, 1 ready (modules loaded), -1 unavailable
    lsfg_modules mods;
    lsfg_chain *chain; VkExtent2D ext; int flow, quality; size_t gens;   // gens: the generated frames a game frame can have in this chain; quality: its shader set
    vka_img *out[LSFG_MAX_GENERATIONS]; VkImageView out_view[LSFG_MAX_GENERATIONS];
    VkCommandPool pool; struct { VkCommandBuffer cb; VkFence fence; vka_img *held, *raw; int timed, serial, flow, probed; size_t ng; uint64_t probe_count; unsigned cgen; } fr[NFG]; unsigned fi;
    unsigned cgen, still_frames;   // cgen: the chain made (counted; the GPU time's average starts again); still_frames: game frames not generated for a still picture
    lsfg_pacer pacer; uint64_t count; uint32_t warm_streak; size_t prev_ng;
    double out_period, longer_since;   // the output period the window's frame rate is set for, and since when a longer one is wanted
    // The still-picture check (still_*): the probe image of each submission copied to the host, the last one read, and how many game frames in a row matched
    VkBuffer probe_buf; VkDeviceMemory probe_mem; uint8_t *probe_map, *probe_last; VkDeviceSize probe_stride; size_t probe_bytes; uint64_t probe_last_count; uint32_t still;
    size_t fit_held, fit_pending; double fit_since; int fit_set;   // the refresh cap's held verdict (cap_hold)
    int auto_flow, af_user, af_dir; double af_since, fg_ms, fg_at;   // the flow the GPU time allows (autoflow), the GPU time's average and when it was last measured
    int in_pre[2], in_mv[2];           // each chain input holds the picture without UI / its frame had DLSS motion vectors (vka_fgui.c)
} F;

// The pacing seam: all the frame generation takes from the pacer (lsfg/lsfg_pacer.c, GPL-3.0-or-later) is a plan (warm, the generated frames for the next game frame),
// the smoothed game frame interval, the count it is told was generated, and its floor for the status. A pacer of another licence would replace these five.
// now: the game frame's time (DM_LSFG_PACE_GAME) or the present's; the pacer's interval sample (vka_fg_pace.h vka_fg_sample) from the game's period, the refresh, the
// generated frames of the frame before (F.prev_ng) and the present thread's waits (to acquire an image, for the game), so a stall of the display pacing itself is not
// taken as the game's interval
typedef struct { int warm; size_t generations; } fg_pace;
static fg_pace pace_plan(int decoupled, double min_base, int mult, int target, size_t capacity, double now, double period, uint64_t rns, double acquire_wait, double game_wait) {
    F.pacer.decoupled = decoupled; F.pacer.min_base = (float)min_base;
    int throttled;
    float sample = vka_fg_sample(&F.pacer, period, rns, now, F.prev_ng, acquire_wait, game_wait, &throttled);
    lsfg_plan p = lsfg_pacer_plan_paced(&F.pacer, capacity, mult, target, now, sample);
    return (fg_pace){p.warm, p.generations};
}
static double pace_interval(void) { return F.pacer.smoothed_interval; }
static void pace_issued(size_t n) { F.pacer.issued = n; }
static void pace_reset(void) { lsfg_pacer_reset(&F.pacer); }
static float pace_floor(void) { return lsfg_pacer_floor(&F.pacer); }
static char g_unav[256];   // why LSFG is unavailable (the status again after the fallback's)
static void unavailable(const char *why, const char *a) { F.state = -1; reason(why, a); snprintf(g_unav, sizeof g_unav, "%s", g_reason); atomic_store(&g_state, -1); VRED("frame generation unavailable: %s", g_reason); }

// The translated 4.0 graph uses FP32 and real views for missing levels.
// Its first pass has a 32 x 32 workgroup and eight independent storage images.
static int device_ok(int v4) {
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f12};
    vk.vkGetPhysicalDeviceFeatures2(V.pd, &f2);
    const VkPhysicalDeviceLimits *lim = &V.props.limits;
    const char *miss = !f2.features.shaderStorageImageWriteWithoutFormat ? "shaderStorageImageWriteWithoutFormat" :
                       !f2.features.shaderStorageImageExtendedFormats ? "shaderStorageImageExtendedFormats" : NULL;
    if (!miss && v4) {
        if (!f12.vulkanMemoryModel) miss = "vulkanMemoryModel for LSFG 4.0";
        else if (lim->maxComputeWorkGroupInvocations < 1024 || lim->maxComputeWorkGroupSize[0] < 32 ||
                 lim->maxComputeWorkGroupSize[1] < 32) miss = "32x32 compute workgroups for LSFG 4.0";
        else if (lim->maxPerStageDescriptorStorageImages < 8 || lim->maxDescriptorSetStorageImages < 8)
            miss = "eight storage images per stage for LSFG 4.0";
    } else if (!miss) {
        miss = !f12.shaderFloat16 ? "shaderFloat16" : !V.null_desc ? "null descriptors (robustness2)" : NULL;
    }
    VkFormat fmts[] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8_UNORM,
                        v4 ? VK_FORMAT_R16G16_SFLOAT : VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16_SFLOAT};
    for (int i = 0; i < (v4 ? 4 : 3) && !miss; i++) {
        VkFormatProperties fp; vk.vkGetPhysicalDeviceFormatProperties(V.pd, fmts[i], &fp);
        VkFormatFeatureFlags need = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        if ((fp.optimalTilingFeatures & need) != need)
            miss = v4 ? "filtered storage images of R8, RGBA8, R16F or RG16F" : "storage images of R8, RGBA8 or RGBA16F";
    }
    if (miss) { unavailable("the GPU lacks %s", miss); return 0; }
    return 1;
}

static int load(void) {
    if (F.state) return F.state > 0;
    const char *path = getenv("DM_LSFG_DLL");
    if (!path || !*path) { unavailable("%s", "no Lossless.dll (the launcher looks in Documents/Emulation/bios, Switch2 and the app's files; or pick it in the launcher)"); return 0; }
    uint64_t t0 = now_ns();
    int r = lsfg_dll_load(path, &F.mods);
    if (r) { char b[200]; snprintf(b, sizeof b, "%s: %s", path, lsfg_status_name(r)); unavailable("%s", b); return 0; }
    if (!device_ok(F.mods.lsfg4)) { lsfg_modules_free(&F.mods); return 0; }
    VLOG("frame generation: LSFG %s, %d shaders from %s (%.1f ms)%s", F.mods.lsfg4 ? "4.0" : "3.1",
         F.mods.n, path, (now_ns() - t0) / 1e6, F.mods.lsfg4 ? ", DXBC to SPIR-V" : F.mods.quality ? ", with the quality set" : ", performance only");
    F.state = 1;
    return 1;
}

// The snapshots each finished submission of LSFG's read (vka_fgui.c pins), released without waiting (vka_fg_unpin_done)
static void lsfg_unpin_done(void) {
    for (int i = 0; i < NFG; i++) if (F.fr[i].fence && vk.vkWaitForFences(V.dev, 1, &F.fr[i].fence, VK_TRUE, 0) == VK_SUCCESS) vka_fgui_unpin((unsigned)i);
}
static void teardown(void) {
    if (!F.chain && !F.out[0]) return;
    vka_queue_idle();   // (a CPU wait: a gate holding the queue opens, vka_dev.c)
    vka_fg_unpin_done();
    for (int i = 0; i < NFG; i++) {
        if (F.fr[i].held) { vka_tex_drop(F.fr[i].held); F.fr[i].held = NULL; }
        if (F.fr[i].raw) { vka_tex_drop(F.fr[i].raw); F.fr[i].raw = NULL; }
    }
    lsfg_chain_free(F.chain); F.chain = NULL;
    for (int i = 0; i < LSFG_MAX_GENERATIONS; i++) {
        if (F.out_view[i]) vk.vkDestroyImageView(V.dev, F.out_view[i], NULL);
        F.out_view[i] = VK_NULL_HANDLE;
        if (F.out[i]) vka_tex_drop(F.out[i]);   // the last reference: destroyed by vka_tex.c (with the views the present made of it)
        F.out[i] = NULL;
    }
    pace_reset(); F.count = 0; F.warm_streak = 0; F.prev_ng = 0; F.out_period = 0; F.longer_since = 0;
    memset(F.in_pre, 0, sizeof F.in_pre); memset(F.in_mv, 0, sizeof F.in_mv); vka_fgui_post_reset();
    if (F.probe_buf) vk.vkDestroyBuffer(V.dev, F.probe_buf, NULL);
    if (F.probe_mem) vk.vkFreeMemory(V.dev, F.probe_mem, NULL);
    free(F.probe_last);
    F.probe_buf = VK_NULL_HANDLE; F.probe_mem = VK_NULL_HANDLE; F.probe_map = F.probe_last = NULL; F.probe_last_count = 0; F.still = 0;
    for (int i = 0; i < NFG; i++) F.fr[i].probed = 0;
    F.fit_set = 0; F.fit_since = 0; F.fg_ms = 0; F.fg_at = 0;
}

// The still-picture check (DM_LSFG_STILL=0: off, live). Between two identical game frames frame generation makes identical frames: GPU time and power for nothing (a paused
// menu, a loading screen, a still dialogue box). Each submission that runs the shared passes copies the chain's small flow image (lsfg_chain_probe, R8 or RGBA8 at 1/4 of the flow's
// size) into a host-visible buffer; once its fence is done (looked at without waiting, in frame order) it is compared byte for byte with the frame before. After two
// matches in a row (three identical frames) the next game frames generate nothing until one differs. Exact equality only: a frame that changes at all generates, so motion
// is never cut, and the decision is a frame late at most (the first moving frame after a still stretch has no generated frame before it)
static int probe_make(VkExtent2D e) {
    F.probe_bytes = (size_t)e.width * e.height * (F.mods.lsfg4 ? 4 : 1);
    VkDeviceSize n = F.probe_bytes; F.probe_stride = (n + 255) & ~(VkDeviceSize)255;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = F.probe_stride * NFG, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkResult r = vk.vkCreateBuffer(V.dev, &bi, NULL, &F.probe_buf);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetBufferMemoryRequirements(V.dev, F.probe_buf, &mr);
    uint32_t t = r ? UINT32_MAX : vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (!r && t == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &F.probe_mem);
    if (!r) r = vk.vkBindBufferMemory(V.dev, F.probe_buf, F.probe_mem, 0);
    void *map = NULL; if (!r) r = vk.vkMapMemory(V.dev, F.probe_mem, 0, VK_WHOLE_SIZE, 0, &map);
    if (!r && !(F.probe_last = malloc((size_t)n))) r = VK_ERROR_OUT_OF_HOST_MEMORY;
    if (r) { VRED("frame generation: still-picture buffer: %d (the check is off)", r); if (F.probe_buf) vk.vkDestroyBuffer(V.dev, F.probe_buf, NULL); if (F.probe_mem) vk.vkFreeMemory(V.dev, F.probe_mem, NULL);
             F.probe_buf = VK_NULL_HANDLE; F.probe_mem = VK_NULL_HANDLE; return 0; }
    F.probe_map = map;
    return 1;
}
static void probe_poll(void) {   // every finished submission's probe, oldest first
    for (;;) {
        int j = -1;
        for (int i = 0; i < NFG; i++) if (F.fr[i].probed && (j < 0 || F.fr[i].probe_count < F.fr[j].probe_count)) j = i;
        if (j < 0 || vk.vkWaitForFences(V.dev, 1, &F.fr[j].fence, VK_TRUE, 0) != VK_SUCCESS) return;
        F.fr[j].probed = 0;
        size_t n = F.probe_bytes; const uint8_t *p = F.probe_map + (size_t)j * F.probe_stride;
        int same = F.probe_last_count && F.fr[j].probe_count == F.probe_last_count + 1 && !memcmp(p, F.probe_last, n);
        F.still = same ? F.still + 1 : 0;
        memcpy(F.probe_last, p, n); F.probe_last_count = F.fr[j].probe_count;
    }
}

// An output as a vka_img, so the present shows it as it shows the window texture (blit or the rotated copy) and keeps it alive while it reads it
static vka_img *out_new(VkExtent2D e, int i, VkImageView *view) {
    return fg_image(e, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, i, view);
}

static int rebuild_now(VkExtent2D e, int flow, size_t gens, int quality);
// On the present thread, which the game's thread waits for: the gates' time stands still meanwhile (vka_gate_host_stall), or a GPU wait for the game's next signal
// ran out during the chain's 327 ms and banned its event for the rest of the run
static int rebuild(VkExtent2D e, int flow, size_t gens, int quality) { vka_gate_host_stall(1); int ok = rebuild_now(e, flow, gens, quality); vka_gate_host_stall(0); return ok; }
static int rebuild_now(VkExtent2D e, int flow, size_t gens, int quality) {
    teardown();
    // Only the outputs the chain can write (one per generated frame it has room for): all three before, two full-size RGBA8 images (16.6 MB at 1080p) never written at 2x
    VkImage imgs[LSFG_MAX_GENERATIONS] = {0};
    for (size_t i = 0; i < gens && i < LSFG_MAX_GENERATIONS; i++) { if (!(F.out[i] = out_new(e, (int)i, &F.out_view[i]))) { teardown(); return 0; } imgs[i] = F.out[i]->img; }
    uint64_t t0 = now_ns();
    F.chain = lsfg_chain_new(&F.mods, e, flow ? flow / 100.0f : 1.0f, gens, quality, imgs, F.out_view);
    if (!F.chain) { teardown(); return 0; }
    F.ext = e; F.flow = flow; F.gens = gens; F.quality = quality; F.cgen++;
    { VkExtent2D pe; lsfg_chain_probe(F.chain, &pe); probe_make(pe); }   // (without it the still-picture check is off)
    VLOG("frame generation: chain for %ux%u, %s shaders, up to %zu generated frames, made in %.1f ms", e.width, e.height, F.mods.lsfg4 ? "LSFG 4.0" : quality ? "quality" : "performance", gens, (now_ns() - t0) / 1e6);
    return 1;
}

// GPU time of the frame generation (DM_LSFG_GPUTIME=0: off, live): a timestamp after the first barrier of each game frame's command buffer and one before its last,
// read back when its fence is next waited for. Every 600 game frames with generated frames, one log line: the average and the longest, the generated frames a game
// frame, and the order (DM_LSFG_SCHED). The copy of the window texture into the chain is in it
static struct { int ok; VkQueryPool qp; PFN_vkCmdResetQueryPool reset; PFN_vkCmdWriteTimestamp write; PFN_vkGetQueryPoolResults get; double tick; } T;
static struct { int serial; unsigned n, cgen; double sum, max, ng; } TA;   // over one chain and one order
static int gputime_ok(void) {
    if (T.ok) return T.ok > 0;
    T.ok = -1;
    PFN_vkCreateQueryPool create = (PFN_vkCreateQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCreateQueryPool");
    T.reset = (PFN_vkCmdResetQueryPool)vk.vkGetDeviceProcAddr(V.dev, "vkCmdResetQueryPool");
    T.write = (PFN_vkCmdWriteTimestamp)vk.vkGetDeviceProcAddr(V.dev, "vkCmdWriteTimestamp");
    T.get = (PFN_vkGetQueryPoolResults)vk.vkGetDeviceProcAddr(V.dev, "vkGetQueryPoolResults");
    VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2 * NFG};
    if (!create || !T.reset || !T.write || !T.get || V.props.limits.timestampPeriod <= 0 || create(V.dev, &ci, NULL, &T.qp)) { VLOG("frame generation: no GPU timestamps"); return 0; }
    double vka_ts_tick_ns(void); T.tick = vka_ts_tick_ns();   // (the tick measured against the host clock where the driver's period is off: vka_exec.c)
    if (!(T.tick > 0)) T.tick = V.props.limits.timestampPeriod;
    T.ok = 1;
    return 1;
}
static void gputime_take(unsigned k) {   // slot k's fence is signalled
    if (!F.fr[k].timed) return;
    F.fr[k].timed = 0;
    uint64_t t[2];
    if (T.get(V.dev, T.qp, 2 * k, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) || t[1] <= t[0]) return;
    if (TA.serial != F.fr[k].serial || TA.cgen != F.fr[k].cgen) { memset(&TA, 0, sizeof TA); TA.serial = F.fr[k].serial; TA.cgen = F.fr[k].cgen; }
    double ms = (double)(t[1] - t[0]) * T.tick / 1e6;
    if (F.fr[k].ng && F.fr[k].flow == F.flow) { F.fg_ms = F.fg_ms > 0 ? F.fg_ms + (ms - F.fg_ms) * 0.1 : ms; F.fg_at = mono_s(); }   // (autoflow: this chain's frames that generated)
    if (F.fr[k].ng && VKA_ENV("DM_FG_TIMINGS", 0)) VLOG("LSFG GPU: %.2f ms", ms);
    TA.n++; TA.sum += ms; TA.ng += (double)F.fr[k].ng; if (ms > TA.max) TA.max = ms;
    if (TA.n == 600) {
        VLOG("frame generation: GPU %.2f ms a game frame on average (%.2f at most), %.2f generated frames a game frame, %s order, %s shaders, %ux%u flow %d%%; %u game frames "
             "not generated meanwhile for a still picture", TA.sum / TA.n, TA.max, TA.ng / TA.n, TA.serial ? "serial (DM_LSFG_SCHED=0)" : "wavefront",
             F.mods.lsfg4 ? "LSFG 4.0" : F.quality ? "quality" : "performance", F.ext.width, F.ext.height, F.flow, F.still_frames);
        int s = TA.serial; unsigned cg = TA.cgen; memset(&TA, 0, sizeof TA); TA.serial = s; TA.cgen = cg; F.still_frames = 0;
    }
}

// DM_LSFG_DUMP=<n> (live; set it again to another value to dump again): the next n game frames that generate write their chain's images and their generated frames as
// PNGs into the DM_CTL folder (lsfg-<count>-<name>.png), after the frame generation's submission is done; the present waits for it (a diagnostic: the frame hitches).
// RGBA8 as it is, R8 as grey, RGBA16F (motion) channel by channel as grey around 128 scaled to the largest magnitude, logged
static float half_f(uint16_t h) {
    uint32_t s = h >> 15, e = h >> 10 & 31, m = h & 1023; float v = e == 0 ? m / 16777216.0f : e == 31 ? 65504.0f : (1.0f + m / 1024.0f) * (float)(1u << e) / 32768.0f;
    return s ? -v : v;
}
static void fg_dump(unsigned k, uint64_t count, size_t ng) {
    lsfg_dbg_img im[16]; int n = lsfg_chain_debug_images(F.chain, im, 12);
    for (size_t g = 0; g < ng && n < 16; g++) { static const char *gn[3] = {"gen0", "gen1", "gen2"}; im[n++] = (lsfg_dbg_img){F.out[g]->img, F.ext, VK_FORMAT_R8G8B8A8_UNORM, gn[g]}; }
    VkDeviceSize off[16], tot = 0;
    for (int i = 0; i < n; i++) { int bpp = im[i].fmt == VK_FORMAT_R8_UNORM ? 1 : im[i].fmt == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4; off[i] = tot; tot += ((VkDeviceSize)im[i].ext.width * im[i].ext.height * bpp + 255) & ~(VkDeviceSize)255; }
    vk.vkWaitForFences(V.dev, 1, &F.fr[k].fence, VK_TRUE, 2000000000ull);
    VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; void *map = NULL; VkCommandBuffer cb = VK_NULL_HANDLE; VkFence fe = VK_NULL_HANDLE;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = tot, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkResult r = vk.vkCreateBuffer(V.dev, &bi, NULL, &buf);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetBufferMemoryRequirements(V.dev, buf, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (!r && t == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &mem);
    if (!r) r = vk.vkBindBufferMemory(V.dev, buf, mem, 0);
    if (!r) r = vk.vkMapMemory(V.dev, mem, 0, VK_WHOLE_SIZE, 0, &map);
    static VkCommandBuffer dcb;   // (one for every dump, from the frame generation's pool: the table has no vkFreeCommandBuffers)
    VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = F.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    if (!r && !dcb) r = vk.vkAllocateCommandBuffers(V.dev, &ca, &dcb);
    cb = dcb; if (!r) vk.vkResetCommandBuffer(cb, 0);
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (!r) r = vk.vkCreateFence(V.dev, &fi, NULL, &fe);
    if (!r) {
        VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        vk.vkBeginCommandBuffer(cb, &cbi); vka_barrier(cb);
        for (int i = 0; i < n; i++) { VkBufferImageCopy c = {off[i], 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {im[i].ext.width, im[i].ext.height, 1}}; vk.vkCmdCopyImageToBuffer(cb, im[i].img, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &c); }
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        vk.vkEndCommandBuffer(cb);
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
        pthread_mutex_lock(&V.qmu); r = vk.vkQueueSubmit(V.q, 1, &si, fe); pthread_mutex_unlock(&V.qmu);
        if (!r) r = vk.vkWaitForFences(V.dev, 1, &fe, VK_TRUE, 2000000000ull);
    }
    char line[600]; int o = snprintf(line, sizeof line, "frame generation: dump of game frame %llu (%zu generated, %ux%u, flow %d%%):", (unsigned long long)count, ng, F.ext.width, F.ext.height, F.flow);
    for (int i = 0; !r && i < n; i++) {
        int w = (int)im[i].ext.width, h = (int)im[i].ext.height; uint8_t *rgb = malloc((size_t)w * h * 3); if (!rgb) break;
        const uint8_t *s = (const uint8_t *)map + off[i]; float mx[3] = {0, 0, 0};
        if (im[i].fmt == VK_FORMAT_R16G16B16A16_SFLOAT) {
            const uint16_t *p = (const uint16_t *)s;
            for (size_t q = 0; q < (size_t)w * h; q++) for (int c = 0; c < 3; c++) { float v = fabsf(half_f(p[4 * q + c])); if (v > mx[c] && v < 65504.0f) mx[c] = v; }
            for (size_t q = 0; q < (size_t)w * h; q++) for (int c = 0; c < 3; c++) { float v = mx[c] > 0 ? half_f(p[4 * q + c]) / mx[c] : 0; if (v > 1) v = 1; if (v < -1) v = -1; rgb[3 * q + c] = (uint8_t)(128 + v * 127); }
        } else if (im[i].fmt == VK_FORMAT_R8_UNORM) { for (size_t q = 0; q < (size_t)w * h; q++) rgb[3 * q] = rgb[3 * q + 1] = rgb[3 * q + 2] = s[q]; }
        else { for (size_t q = 0; q < (size_t)w * h; q++) { rgb[3 * q] = s[4 * q]; rgb[3 * q + 1] = s[4 * q + 1]; rgb[3 * q + 2] = s[4 * q + 2]; } }
        char path[1200]; snprintf(path, sizeof path, "%s/lsfg-%llu-%s.png", vka_ctl_dir(), (unsigned long long)count, im[i].name);
        int ok = vka_png_rgb(path, rgb, w, h); free(rgb);
        if (o < (int)sizeof line) o += snprintf(line + o, sizeof line - (size_t)o, " %s %dx%d%s", im[i].name, w, h, ok ? "" : " (not written)");
        if (im[i].fmt == VK_FORMAT_R16G16B16A16_SFLOAT && o < (int)sizeof line) o += snprintf(line + o, sizeof line - (size_t)o, " [max %.3g %.3g %.3g]", mx[0], mx[1], mx[2]);
    }
    if (r) VLOG("frame generation: dump of game frame %llu failed (%d)", (unsigned long long)count, r); else VLOG("%s", line);
    if (fe) vk.vkDestroyFence(V.dev, fe, NULL);
    if (buf) vk.vkDestroyBuffer(V.dev, buf, NULL);
    if (mem) vk.vkFreeMemory(V.dev, mem, NULL);
}

static VkResult vela_fg_submit(VkCommandBuffer cb, VkFence fence) {
    return vka_submit_fence(cb, 0, fence, 0);
}

// Compare explicit B and Adaptive against the same pre-generation grid slot.
// A bridge return after this cutoff is a host miss, not display feedback.
static int vela_scheduled(const vka_vela_api *api, const VelaFgInput *in, VkFormat fmt, VelaFgOutput *out,
                          VelaDispatchStats *stats, double period, int adaptive, int reset) {
    static VelaPredictor predictor;
    static struct {
        unsigned inputs, measured, missed, slack, pending, eligible, waits, expired, overrun, fallback;
        uint64_t waited, peak;
    } w;
    if (reset || w.inputs == 120) memset(&w, 0, sizeof w);
    if (reset || !in->interpolate) memset(&predictor, 0, sizeof predictor);
    uint64_t refresh = vka_refresh_ns();
    uint64_t deadline = in->interpolate ? vka_midpoint_deadline((uint64_t)(period * 0.5e9)) : 0;
    uint64_t start = now_ns();
    VelaSchedule s = vela_schedule(&predictor, refresh, deadline > start ? deadline - start : 0);
    s.adaptive = adaptive;
    int ok = api->interpolate_scheduled(VELA_FG_MLFI_FG2, in, fmt, vela_fg_submit, out, stats, &s);
    uint64_t end = now_ns();
    ++w.inputs;
    w.fallback += stats->active != VELA_CONCURRENT_2;
    w.pending += s.pending;
    w.eligible += s.pending && s.allowance_ns;
    w.slack += s.allowance_ns != 0;
    w.expired += s.timed_out;
    w.overrun += vela_overrun(&s);
    w.waits += s.waited_ns != 0;
    w.waited += s.waited_ns;
    if (s.waited_ns > w.peak) w.peak = s.waited_ns;
    if (ok && deadline && out->image && s.ready_ns && stats->active == VELA_CONCURRENT_2 &&
        end > start + s.ready_ns + s.waited_ns) {
        ++w.measured;
        w.missed += end > deadline;
        vela_complete(&predictor, &s, end - start);
    } else {
        // Do not carry a timing prediction across idle, cuts, resets or fallback.
        memset(&predictor, 0, sizeof predictor);
    }
    if (w.inputs == 120 || VKA_ENV("DM_FG_TIMINGS", 0))
        VLOG("Vela schedule policy=%s window=%u measured=%u host_miss=%u slack=%u sr_pending=%u eligible=%u waits=%u "
             "expired=%u overrun=%u fallback_inputs=%u wait_total_us=%.1f wait_max_us=%.1f estimate_ms=%.3f",
             adaptive ? "adaptive" : "B", w.inputs, w.measured, w.missed, w.slack, w.pending, w.eligible, w.waits,
             w.expired, w.overrun, w.fallback, w.waited / 1e3, w.peak / 1e3, predictor.cost_ns / 1e6);
    return ok;
}

static int vela_fg(struct vka_pair *pair, int changed, uint64_t serial, int format, const int *crop, double period, uint64_t fence, vka_img **gen,
                   double *hold, double *out_period, double game_t) {
    static vka_img *output;
    static VkImageView output_view;
    static uint64_t ticket;
    static double last;
    static int failed, previous_plan = -1, previous_active = -1;
    static unsigned idle_count;
    static int previous_policy = VELA_AUTO;
    const int policy = VKA_ENV("DM_VELA_DISPATCH", VELA_AUTO);
    const int plan = vela_requested_plan(policy);
    const char *model = "MLFI FG2";
    if (changed || previous_plan != plan) {
        last = 0;
        ticket = 0;
        failed = 0;
        previous_plan = plan;
        previous_active = -1;
    }
    extern VkResult vka_tl_wait(VkSemaphore, uint64_t, uint64_t);
    if (!V.vela_fg || failed) {
        atomic_store(&g_state, -1); vka_fps_fg(-1, 1); reason("%s", "Vela NPU unavailable"); return 0;
    }
    static vkft_rate rate;
    int limit = &nxhost_fps_limit_get ? nxhost_fps_limit_get() : 0;
    if (limit > 0 && period < 1.0 / limit) period = 1.0 / limit;
    if (game_t <= 0) game_t = mono_s();
    int before = rate.state, old_target = rate.target;
    int step = vkft_fg2_step(&rate, VKA_ENV("DM_VELA_FG_TARGET", 0), limit, game_t, changed);
    if (changed || before != rate.state || old_target != rate.target)
        VLOG("MLFI FG2 target=%d native=%.2f %s", rate.target, rate.fps,
             step == VKFT_MEASURE ? "measuring" : step == VKFT_PAUSE ? "paused" : "active");
    if (step == VKFT_MEASURE || step == VKFT_PAUSE) {
        // No graph, history copies or pacing of originals while paused.
        // Re-prime the history and dispatch policy when generation resumes.
        last = 0;
        ticket = 0;
        char msg[96];
        snprintf(msg, sizeof msg, "%s %s · target %d FPS", model, step == VKFT_PAUSE ? "paused" : "measuring", rate.target);
        reason("%s", msg);
        atomic_store(&g_state, 2); vka_fps_fg(2, 1);
        return 0;
    }
    double slot = period / 2;
    if (rate.target && slot < 1.0 / rate.target) slot = 1.0 / rate.target;
    const vka_vela_api *api = vka_vela_get();
    if (!api) { failed = 1; atomic_store(&g_state, -1); vka_fps_fg(-1, 1); reason("%s", "Vela HTP unavailable"); return 0; }
    if (!V.vela_fg40) {
        failed = 1; atomic_store(&g_state, -1); vka_fps_fg(-1, 1); reason("%s", "MLFI shader features unavailable"); return 0;
    }
    if (fence && vka_tl_wait(V.tl, fence, vka_hang_ns()) != VK_SUCCESS) return 0;
    vka_img *im = vka_tex_acquire(serial);
    if (!im) return 0;
    int x = crop ? crop[0] : 0, y = crop ? crop[1] : 0;
    int w = crop && crop[2] > 0 ? crop[2] : (int)im->w, h = crop && crop[3] > 0 ? crop[3] : (int)im->h;
    uint8_t kind = im->f.kind;
    VkFormat read_fmt = own_fmt(im, format, &kind);
    if (!read_fmt) read_fmt = raw_unorm_twin(im->f.vk);
    VkFormat copy_fmt = read_fmt != im->f.vk ? read_fmt : VK_FORMAT_UNDEFINED;
    if (im->aspect != VK_IMAGE_ASPECT_COLOR_BIT || im->samples != 1 || !im->inited || kind ||
        !(im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        x < 0 || y < 0 || w <= 0 || h <= 0 || w > (int)im->w-x || h > (int)im->h-y) {
        last=0; vka_tex_drop(im); return 0;
    }
    extern uint64_t dm_render_output_extent(void) __attribute__((weak));
    uint64_t extent = dm_render_output_extent ? dm_render_output_extent() : 0;
    VkExtent2D target = {extent ? (uint32_t)(extent >> 32) : (uint32_t)w,
                         extent ? (uint32_t)extent : (uint32_t)h};
    VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_BLIT_SRC_BIT;
    if (copy_fmt) {
        int direct = copy_fmt == VK_FORMAT_R8G8B8A8_UNORM && target.width == (uint32_t)w && target.height == (uint32_t)h;
        needed = VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if (!direct) needed |= VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    }
    VkFormatProperties props;
    vk.vkGetPhysicalDeviceFormatProperties(V.pd, read_fmt, &props);
    if ((props.optimalTilingFeatures & needed) != needed) { last = 0; vka_tex_drop(im); return 0; }
    if (copy_fmt) {
        static int told;
        if (!told++) VLOG("%s: copy window pixels in VkFormat %d from image format %d, crop %dx%d -> %ux%u",
                          model, read_fmt, im->f.vk, w, h, target.width, target.height);
    }
    if (!output || output->w != target.width || output->h != target.height) {
        if (output) {
            vka_queue_idle();
            vk.vkDestroyImageView(V.dev, output_view, NULL);
            vka_tex_drop(output);
        }
        output = out_new(target, LSFG_MAX_GENERATIONS, &output_view);
        if (!output) { vka_tex_drop(im); return 0; }
        last = 0;
        VLOG("%s midpoint target %ux%u", model, target.width, target.height);
    }
    static int previous_mode = VKFT_CONTROL, no_prediction;
    int requested_mode = VKA_ENV("DM_VELA_LATENCY", VKFT_CONTROL);
    int mode = period > 0 ? vkft_response(requested_mode, api->extrapolate && !no_prediction) : VKFT_CONTROL;
    int instant = mode == VKFT_INSTANT;
    int mode_changed = mode != previous_mode;
    if (mode_changed || changed)
        VLOG("Vela FG2 response requested=%d active=%d real_first=%d", requested_mode, mode, instant);
    // Changing sides of the original changes the time represented by
    // the generated slot. Prime once without reloading the graph.
    if (instant != (previous_mode == VKFT_INSTANT)) last = 0;
    previous_mode = mode;
    if (!vka_present_response(pair, mode, slot)) {
        last = 0;
        vka_tex_drop(im);
        return 0;
    }
    double interval = game_t-last;
    VelaFgInput input = {im->img, {{x,y,0},{x+w,y+h,1}}, ++ticket,
                         step == VKFT_GENERATE && last > 0 && interval > 0 && interval < 0.125,
                         plan, target, output->img, output_view};
    last = game_t;
    VelaFgOutput out = {0};
    VelaDispatchStats stats = {0};
    int adaptive = policy == VELA_ADAPTIVE;
    int reset = ticket == 1 || policy != previous_policy || mode_changed;
    int scheduled = (adaptive || policy == VELA_CONCURRENT_2) && api->interpolate_scheduled;
    // In Instant the original has already advanced the grid. Previewing
    // the next slot now budgets the prediction, never the original.
    vka_vela_api route = *api;
    if (instant) route.interpolate_scheduled = api->extrapolate;
    int ok;
    if (scheduled) ok = vela_scheduled(&route, &input, copy_fmt, &out, &stats, period, adaptive, reset);
    else if (instant) ok = api->extrapolate(VELA_FG_MLFI_FG2, &input, copy_fmt, vela_fg_submit, &out, &stats, NULL);
    else ok = api->interpolate_dispatch(VELA_FG_MLFI_FG2, &input, copy_fmt, vela_fg_submit, &out, &stats);
    previous_policy = policy;
    vka_tex_drop(im);
    static const char *const plans[] = {"baseline", "A", "B", "C"};
    if (instant && ok == VELA_FG_NO_PREDICTION) {
        no_prediction = 1;
        last = 0;
        VLOG("Vela FG2: prediction unavailable, resuming midpoint interpolation");
        return 0;
    }
    int idle = ok == VELA_FG_IDLE;
    if (stats.inputs <= 1) idle_count = 0;
    idle_count += idle;
    int active = vela_dispatch(stats.active);
    int timings = VKA_ENV("DM_FG_TIMINGS", 0);
    const char *requested = adaptive ? (scheduled ? "Adaptive" : "Adaptive (legacy bridge)") : plans[plan];
    if (reset || active != previous_active || !ok || stats.inputs == 120 || timings) {
        previous_active = active;
        VLOG("Vela %s requested=%s active=%s %s HVX SR/FG=4/%d%s", model, requested, plans[active],
             vela_concurrent(active) ? "concurrent" : "serial", vela_fg_threads(active), plan != active ? " fallback" : "");
        if (stats.inputs && (stats.pairs || idle_count || !ok)) {
            unsigned attempts = stats.fg_calls + stats.busy;
            VLOG("Vela %s window=%u idle=%u pairs=%u generated=%u skipped=%u (%.1f%%) busy=%u cuts=%u errors=%u "
                 "host_overlaps=%llu rejected=%u pack=%.2f ms FG calls=%u queue=%.2f ms graph=%.2f ms SR calls=%u queue=%.2f ms graph=%.2f ms",
                 model, stats.inputs, idle_count, stats.pairs, stats.generated, stats.pairs - stats.generated,
                 stats.pairs ? 100. * (stats.pairs - stats.generated) / stats.pairs : 0., stats.busy, stats.cuts, stats.errors,
                 (unsigned long long)stats.overlaps, stats.rejected, stats.pack_ms / stats.inputs, stats.fg_calls,
                 attempts ? stats.fg_queue_ms / attempts : 0., stats.fg_calls ? stats.fg_ms / stats.fg_calls : 0.,
                 stats.sr_calls, stats.sr_calls ? stats.sr_queue_ms / stats.sr_calls : 0.,
                 stats.sr_calls ? stats.sr_ms / stats.sr_calls : 0.);
        }
    }
    if (!ok) { failed=1; atomic_store(&g_state, -1); vka_fps_fg(-1, 1); reason("%s graph failed", model); return 0; }
    char status[224], sr[32] = "", fg[32] = "", counts[112] = "";
    if (stats.sr_calls) snprintf(sr, sizeof sr, " · SR %.2f ms", stats.sr_ms / stats.sr_calls);
    if (stats.fg_calls || out.htp_ms > 0)
        snprintf(fg, sizeof fg, " · FG %.2f ms", stats.fg_calls ? stats.fg_ms / stats.fg_calls : out.htp_ms);
    if (stats.pairs || idle_count) snprintf(counts, sizeof counts, " · %u/%u · idle %u · busy %u · cut %u · overlap %llu",
                               stats.generated, stats.pairs, idle_count, stats.busy, stats.cuts, (unsigned long long)stats.overlaps);
    int show_active = adaptive || plan != active;
    char cadence[24] = "2x";
    if (rate.target) snprintf(cadence, sizeof cadence, "target %d FPS", rate.target);
    snprintf(status, sizeof status, "%s %s · %s%s%s · HVX 4/%d%s%s%s%s", model, idle ? "paused" : cadence, requested,
             show_active ? " -> " : "", show_active ? plans[active] : "", vela_fg_threads(active), sr, fg, counts,
             out.busy ? " · busy" : !out.image && !idle ? " · waiting" : "");
    reason("%s", status);
    *out_period = slot;
    if (step == VKFT_HISTORY_ONLY) *hold = slot;
    if (!out.image) { atomic_store(&g_state, 2); vka_fps_fg(2, 1); return 0; }
    gen[0] = output;
    // Use the requested cadence for both images. The observed interval includes FIFO waits
    // caused by our previous desiredPresentTime. Feeding it back extends those same waits.
    *hold = *out_period;
    atomic_store(&g_state, 1); vka_fps_fg(1, 2);
    if (!(ticket % 120) || ticket==2 || timings)
        VLOG("%s HTP 2x: pack %.2f ms, graph %.2f ms, queue %.2f ms", model, out.pack_ms, out.htp_ms, out.htp_queue_ms);
    return 1;
}

// LSFG (vka_fg_frame below: frame generation on, the motion-vector engine not picked)
static int lsfg_frame(uint64_t serial, const int *crop, double period, uint64_t fence, int format, vka_img **gen, double *hold, double *out_period, double game_t, double acquire_wait, double game_wait,
                      int mult, int target, int flow) {
    const char *fbt = fb_text(); int fb = fbt != NULL;   // Native FG picked for a game without the fg_mv row, or without its shaders: LSFG in its place
    if (!load()) {
        static int told; const char *dll = getenv("DM_LSFG_DLL");
        if (fb != told) { told = fb; char b[340]; snprintf(b, sizeof b, "%s%s", fbt ? fbt : "", !dll || !*dll ? "LSFG's DLL is missing, frame generation off" : "LSFG is unavailable, frame generation off");
                          reason("%s", fb ? b : g_unav); if (fb) VLOG("frame generation: %s", b); }
        vka_fps_fg(-1, 1); return 0;
    }
    // The game's frame period is never shorter than the host's frame limit allows (hle_fpslock.c): a game that asks for interval 1 (16.7 ms) but is held to 30 fps has two
    // refreshes of a 60 Hz panel a frame, room for one generated frame, and its output rate is 60, not 120. Donkey Kong Bananza's presents ride the host's tick
    // (DM_PRESENT_INTERVAL=display, 8.3 ms at 120 Hz) whatever its limit
    { int lim = &nxhost_fps_limit_get ? nxhost_fps_limit_get() : 0; if (lim > 0 && period < 1.0 / lim) period = 1.0 / lim; }
    // The window's frame rate: a shorter output period at once, a longer one only after it held for 2 s. DKB switches its own present interval between 1 and 2 (60 and
    // 30 fps) many times a minute, and each switch would change the panel's mode (120 <-> 60 Hz); the generated frames are paced by hold, not by the panel's rate
    double want = target > 0 ? 1.0 / target : period / (mult < 2 ? 2 : mult > 4 ? 4 : mult), tnow = mono_s();
    if (F.out_period <= 0 || want < F.out_period - 1e-4) { F.out_period = want; F.longer_since = 0; }
    else if (want > F.out_period + 1e-4) { if (!F.longer_since) F.longer_since = tnow; else if (tnow - F.longer_since >= 2.0) { F.out_period = want; F.longer_since = 0; } }
    else F.longer_since = 0;
    *out_period = F.out_period;
    vka_img *im = vka_tex_acquire(serial);
    if (!im) return 0;
    vka_fgui_note_present(serial);   // DM_FG_UI_T2T_LOG
    int cx = 0, cy = 0, cw = (int)im->w, ch = (int)im->h;
    if (crop && crop[2] > 0 && crop[3] > 0) { cx = crop[0]; cy = crop[1]; cw = crop[2]; ch = crop[3]; }
    VkFormatProperties fp = {0}; vk.vkGetPhysicalDeviceFormatProperties(V.pd, im->f.vk, &fp);
    if (!im->inited || im->aspect != VK_IMAGE_ASPECT_COLOR_BIT || im->f.kind || im->samples != 1 || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) || cw <= 0 || ch <= 0) {
        VRED_ONCE("frame generation: window texture serial %llu (format %#x) cannot be copied into the chain: not generating", (unsigned long long)im->serial, im->d.format);
        vka_tex_drop(im); F.warm_streak = 0; atomic_store(&g_state, 2); vka_fps_fg(2, 1); return 0;
    }
    // A window texture over an image of another format: copied bit for bit (both 32-bit formats, one sample) into the RGBA8 input (lsfg_chain.c LSFG_FORMAT), so the chain reads it in its own format.
    // Any other format has no such copy into the input: no frame generated
    VkFormat wv = own_fmt(im, format, NULL);
    if (wv && (wv != VK_FORMAT_R8G8B8A8_UNORM || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT) || !(im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT))) {
        VRED_ONCE("frame generation: window texture serial %llu (NVN format %#x, VkFormat %d) shares an image of VkFormat %d (owner serial %llu) and cannot be copied into the chain in its own format: not generating",
                  (unsigned long long)serial, format, wv, im->f.vk, (unsigned long long)im->serial);
        vka_tex_drop(im); F.warm_streak = 0; atomic_store(&g_state, 2); vka_fps_fg(2, 1); return 0;
    }
    // A Vulkan blit out of an sRGB image decodes its colors. Present samples
    // the encoded bytes through an UNORM view, so first copy into an image of
    // that UNORM layout, then let the ordinary blit handle scaling and swizzles.
    VkFormat raw_fmt = !wv ? raw_unorm_twin(im->f.vk) : im->f.vk;
    int normalize = raw_fmt != im->f.vk;
    if (normalize) {
        VkFormatProperties unorm = {0};
        vk.vkGetPhysicalDeviceFormatProperties(V.pd, raw_fmt, &unorm);
        VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT;
        if (!(im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) || (unorm.optimalTilingFeatures & needed) != needed) {
            VRED_ONCE("frame generation: cannot normalize sRGB window format %d", im->f.vk);
            vka_tex_drop(im); F.warm_streak = 0; atomic_store(&g_state, 2); vka_fps_fg(2, 1); return 0;
        }
        fp = unorm;
    }
    if (wv) { static int told; if (!told++) VLOG("frame generation: window texture serial %llu (NVN format %#x, VkFormat %d) shares an image of VkFormat %d (owner serial %llu): copied in its own format",
                                                (unsigned long long)serial, format, wv, im->f.vk, (unsigned long long)im->serial); }
    VkExtent2D e = {(uint32_t)cw, (uint32_t)ch};
    // The chain no larger than the picture on screen (DM_LSFG_FIT=0: the crop's size as before, live). A picture shown smaller than its crop (a 3840x2160 window texture
    // on a 1920x1080 panel, a Picture size under 100 %) is scaled down by the present anyway: the frame goes into the chain at the size it is shown at (a linear blit,
    // as the present's own), the chain's passes and the generated frames have that size, and the present shows them 1:1. Only when both sides are smaller, the format
    // filters linearly, and the frame is blitted (a window texture copied in its own format, wv, cannot be scaled)
    int fit = 0;
    if (!wv && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) && VKA_ENV("DM_LSFG_FIT", 1)) {
        int pw = 0, ph = 0; vka_present_picture_size(cw, ch, &pw, &ph);
        if (pw >= 64 && ph >= 64 && pw < cw && ph < ch) { e = (VkExtent2D){(uint32_t)pw, (uint32_t)ph}; fit = 1; }
    }
    // Room for the generated frames the settings can ask for (each has working images of its own, lsfg_chain.c): the multiplier's, or all with a target rate. A larger
    // multiplier makes the chain again; a smaller one keeps it until it is made again for another reason
    size_t gens = target > 0 ? LSFG_MAX_GENERATIONS : (size_t)((mult < 2 ? 2 : mult > 4 ? 4 : mult) - 1);
    // 4.0 has one graph. Preserve the 3.1 preference across DLL changes.
    int quality = atomic_load(&g_quality) && F.mods.quality;
    if (!F.mods.lsfg4 && atomic_load(&g_quality) && !F.mods.quality) VRED_ONCE("frame generation: quality asked for, but this Lossless.dll has no quality shader set: performance");
    // Autoflow (DM_LSFG_AUTOFLOW=<% of the game's frame interval>, live, default 25; 0 = off): the flow resolution the user picked is the most it uses. While frame
    // generation's measured GPU time (DM_LSFG_GPUTIME; the average of the frames that generated, at this chain's flow) takes more than that share of the game's frame
    // interval for 2 s, the flow drops a step of 25 points (not under 25 %); while a step up would keep it under 0.8 of the share (the time taken to grow with the flow's
    // area) for 10 s, it rises a step, never above the user's. Each step makes the chain again (its pipelines are kept). The pacer only drops generated frames when the
    // game slows; this lowers their cost first
    {
        int user = flow > 0 ? flow : 100, budget = VKA_ENV("DM_LSFG_AUTOFLOW", 25);
        if (budget <= 0 || !F.auto_flow || F.auto_flow > user || F.af_user != user) { F.auto_flow = user; F.af_user = user; F.af_dir = 0; }
        else if (F.fg_ms > 0 && tnow - F.fg_at < 1.0 && pace_interval() > 0) {
            double share = F.fg_ms / (pace_interval() * 1e3) * 100.0, up = F.auto_flow + 25 > user ? user : F.auto_flow + 25;
            int lo = F.auto_flow - 25 < 25 ? 25 : F.auto_flow - 25, hi = (int)up;
            int dir = share > budget && lo < F.auto_flow ? -1 : hi > F.auto_flow && share * (up / F.auto_flow) * (up / F.auto_flow) < budget * 0.8 ? 1 : 0;
            if (dir != F.af_dir) { F.af_dir = dir; F.af_since = tnow; }
            else if (dir && tnow - F.af_since >= (dir < 0 ? 2.0 : 10.0)) {
                int nf = dir < 0 ? lo : hi;
                VLOG("frame generation: flow %d%% -> %d%% (autoflow: GPU %.2f ms a game frame, %.0f%% of the %.1f ms game frame interval, DM_LSFG_AUTOFLOW=%d%%; the setting is %d%%)",
                     F.auto_flow, nf, F.fg_ms, share, pace_interval() * 1e3, budget, user);
                F.auto_flow = nf; F.af_dir = 0; F.fg_ms = 0;
            }
        } else F.af_dir = 0;
        flow = F.auto_flow;
    }
    if (!F.chain || F.ext.width != e.width || F.ext.height != e.height || F.flow != flow || F.gens < gens || F.quality != quality) {
        if (!rebuild(e, flow, gens, quality)) { vka_tex_drop(im); unavailable("%s", "the frame generation chain could not be made (see the [RED] lines)"); vka_fps_fg(-1, 1); return 0; }
    }
    size_t cap = F.gens;   // the generated frames a game frame can have
    // The game frame's interval from the game's side (DM_LSFG_PACE_GAME, live, on): measured here, on the present thread, a present backlog lengthened it, the holds with
    // it, and the backlog kept itself up (Orbitals at 20 fps: the latency grew from 70 to 160 ms and the game fell from 19 to 15 fps within a minute)
    uint64_t rns = VKA_ENV("DM_VK_FG_REFRESH_CAP", 1) ? vka_refresh_ns() : 0;
    int use_game_time = game_t > 0 && VKA_ENV("DM_LSFG_PACE_GAME", 1);
    // decoupled: the game's speed follows its measured rate (hle_fpslock.c sead_rate), not only held by the limiter; DM_LSFG_MIN_FPS: its floor (live)
    fg_pace plan = pace_plan(&nxhost_fps_decoupled && nxhost_fps_decoupled(), VKA_ENV("DM_LSFG_MIN_FPS", 30), mult, target, cap,
                             use_game_time ? game_t : tnow, period, rns, use_game_time ? acquire_wait : 0, game_wait);
    uint64_t count = F.count++;
    int warm = plan.warm && count + 1 >= 2;
    F.warm_streak = warm ? F.warm_streak + 1 : 0;
    size_t ng = warm && F.warm_streak >= 2 ? plan.generations : 0;
    if (ng > cap) ng = cap;
    probe_poll();   // (the still-picture check: the submissions done since; LSFG's chain only)
    int still = ng && F.still >= 2 && F.probe_buf && VKA_ENV("DM_LSFG_STILL", 1);
    if (still) { ng = 0; pace_issued(0); F.still_frames++; }
    // The panel shows one image a refresh (FIFO): more images per game frame than refreshes in the game's period hold the present thread, and the game behind it, to a
    // fraction of its rate. The window asks for the output rate (out_period above), but the system may keep the panel lower: on the Honor phone (LTPO) it sometimes stayed at
    // 60 Hz with the request for 120, and x2 held Donkey Kong Bananza's 60 fps menus at 30 fps (its level was reached 18 s later, int-792f6e4d t1). Generated frames only
    // as many as the refreshes in the game's own period leave room for (its requested period, not the measured interval, which a throttled game would lengthen)
    // DM_VK_FG_REFRESH_CAP=0: no cap (a driver whose display timing reports a refresh the panel does not run at)
    int capped = 0;
    if (ng && rns && period > 0) {
        // The game's frame period: the present's (at least the frame limit's, above), or the measured one when longer. With DM_PRESENT_INTERVAL=display (Donkey Kong
        // Bananza's uncapped mode) every present declares the host's tick (8.3 ms at 120 Hz) whatever the game's own rate, which left no refresh for a generated frame and
        // generation never started; held at 60 on a 120 Hz panel its measured interval came out at 15.3-15.5 ms (1.85 refreshes, under the 1.9 below), where the limit's
        // 16.7 ms leaves room for the one generated frame that fits
        double gp = pace_interval() > period ? pace_interval() : period;
        double n = gp * 1e9 / (double)rns;   // refreshes in a game frame (60 fps on 120.46 Hz: 2.01; on 60.00 Hz: 1.00)
        size_t fit_n = n < 1.9 ? 0 : (size_t)(n + 0.1) - 1;
        // The verdict held (DM_LSFG_CAP_HOLD=<ms>, live, default 3000; 0 = none): a new one is taken after it held for that long, a third of it when it is lower. Generating
        // slows a game whose speed follows its rate, which lengthens its interval and lets it fit, and not generating speeds it up again: Donkey Kong Bananza at 4x on
        // the Thor's 60 Hz panel (Turnip, 2026-11-19) ran 20-25 fps generating and 37 without, and the verdict flipped with the game's 30.3-31.7 ms intervals
        double hold_s = VKA_ENV("DM_LSFG_CAP_HOLD", 3000) / 1000.0;
        if (!F.fit_set || hold_s <= 0) { F.fit_set = 1; F.fit_held = F.fit_pending = fit_n; F.fit_since = 0; }
        else if (fit_n == F.fit_held) { F.fit_pending = fit_n; F.fit_since = 0; }
        else if (fit_n != F.fit_pending || !F.fit_since) { F.fit_pending = fit_n; F.fit_since = tnow; }
        else if (tnow - F.fit_since >= (fit_n < F.fit_held ? hold_s / 3 : hold_s)) { F.fit_held = fit_n; F.fit_since = 0; }
        fit_n = vka_fg_movie_fit(F.fit_held, rns, dm_movie_hz ? dm_movie_hz() : 0);
        if (ng > fit_n) { ng = fit_n; capped = 1; pace_issued(ng); }   // the pacer counts what was generated (its unloaded rate is measured on frames without)
    }

    unsigned k = F.fi % NFG;
    if (!F.fr[k].cb) {
        if (!F.pool) { VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf}; vk.vkCreateCommandPool(V.dev, &pi, NULL, &F.pool); }
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = F.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
        vk.vkAllocateCommandBuffers(V.dev, &ai, &F.fr[k].cb); vk.vkCreateFence(V.dev, &fi, NULL, &F.fr[k].fence);
    }
    if (!fg_slot_ready(F.fr[k].fence)) { vka_tex_drop(im); return 0; }
    F.fi++;
    gputime_take(k); probe_poll();
    vka_fgt_fg_done(k);   // the slot's last timestamps
    vka_fgui_post_done(k);   // the slot's cut decision (DM_FG_CUT_LOG)
    if (F.fr[k].held) { vka_tex_drop(F.fr[k].held); F.fr[k].held = NULL; }
    int direct_raw = normalize && raw_fmt == VK_FORMAT_R8G8B8A8_UNORM && !fit;
    { static int last = -1, n; int path = normalize | direct_raw << 1 | fit << 2 | (wv ? 8 : 0);   // which input copy this window takes (once a change, at most 8 lines)
      if (path != last && n < 8) { last = path; n++; VLOG("frame generation: window VkFormat %d: input %s (normalize %d, direct_raw %d, fit %d)", im->f.vk,
                                                       wv || direct_raw ? "copied bit for bit" : normalize ? "copied raw, then blitted" : "blitted", normalize, direct_raw, fit); } }
    vk.vkResetFences(V.dev, 1, &F.fr[k].fence);
    VkCommandBuffer cb = F.fr[k].cb; vk.vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vk.vkBeginCommandBuffer(cb, &bi);
    vka_crumb_present(cb, CRP_START, "frame generation");   // DM_VK_CRUMBS>=1: the present's lane (vka_exec.c); present_main named the present
    // DM_LSFG_SCHED=0 (live): the generated frames one after another with a barrier before every pass (Eden's order) instead of the wavefront (lsfg_chain.c), for A/B.
    // DM_LSFG_GPUTIME: LSFG's chain only (the motion-vector engine has its own timing, vka_fgmv.c)
    int in_order = !VKA_ENV("DM_LSFG_SCHED", 1), timed = ng && VKA_ENV("DM_LSFG_GPUTIME", 1) && gputime_ok();
    if (timed) T.reset(cb, T.qp, 2 * k, 2);
    vka_barrier(cb);   // the replay's writes to the window texture, and the presents still reading the outputs (earlier submissions)
    if (timed) T.write(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, T.qp, 2 * k);
    vka_fgt_fg_begin(cb, k);
    // DM_FG_UI=layer: the chain reads this frame's picture without UI (vka_fgui.c), when its frame has one of the chain's size
    vka_fgui_frame u; int ugot = vka_fgui_take(serial, &u, k);   // (pinned until this slot's fence)
    if (ugot && u.has_ui) vka_fgui_ndsr_layer(cb, k, im, cx, cy, cw, ch, &u);   // fg_ui_src ndsr: C's UI layer from its window image, before its first read (else no picture without UI)
    VkImage in_c = lsfg_chain_input(F.chain, count);   // the input this frame is copied into
    // ... only while C's UI layer can be put over the generated frames after them (vka_fgpost.h): else the picture with UI
    int want_pre = ugot && u.has_ui && vka_fgui_layer() && u.w == e.width && u.h == e.height && !cx && !cy, cutg = vka_fgui_cut();
    int use_pre = fgpost_use_pre(want_pre, 1, want_pre && vka_fgui_post_can(k, lsfg_chain_input(F.chain, count + 1), in_c));
    if (use_pre) {
        VkImageCopy c = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {u.w, u.h, 1}};   // the snapshot's size, checked equal to the chain's (e) above: the crop is larger when the chain is fitted
        vk.vkCmdCopyImage(cb, u.pre, VK_IMAGE_LAYOUT_GENERAL, in_c, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    } else if (wv || direct_raw) {   // same format layout and no scaling: one copy preserves the encoded bytes
        fg_copy_unorm(cb, im->img, in_c, cx, cy, cw, ch, 0);
    } else {
        VkImage src = im->img;
        // The raw image (normalize, not copied bit for bit above): made here, where it is used, so its first layout change goes with its first copy (a frame that took
        // another input left it unused). Not made: the window texture is blitted directly (its sRGB colors decoded)
        if (normalize) {
            vka_img *raw = F.fr[k].raw; int init_raw = 0;
            if (raw && (raw->w != (uint32_t)cw || raw->h != (uint32_t)ch || raw->f.vk != raw_fmt)) { vka_tex_drop(raw); F.fr[k].raw = raw = NULL; }
            if (!raw) {
                F.fr[k].raw = raw = fg_image((VkExtent2D){(uint32_t)cw, (uint32_t)ch}, raw_fmt, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, LSFG_MAX_GENERATIONS + k, NULL);
                init_raw = 1;
            }
            if (raw) {
                src = raw->img;
                fg_copy_unorm(cb, im->img, src, cx, cy, cw, ch, init_raw);
                vka_barrier(cb);
                cx = cy = 0;
            } else VRED_ONCE("frame generation: the raw copy of sRGB window format %d could not be made: blitted with its colors decoded", im->f.vk);
        }
        VkImageBlit b = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{cx, cy, 0}, {cx + cw, cy + ch, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)e.width, (int32_t)e.height, 1}}};
        vk.vkCmdBlitImage(cb, src, VK_IMAGE_LAYOUT_GENERAL, in_c, VK_IMAGE_LAYOUT_GENERAL, 1, &b, fit ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    }
    vka_fgt_fg_mark(cb, k, 1);   // after the copy (DM_VK_FG_GPUTIME_SPLIT)
    int pa = (int)((count + 1) & 1), pc_ = (int)(count & 1), force = count >= 1 && F.in_pre[pa] != use_pre, dch = count >= 1 && F.in_mv[pa] != u.has_mv;
    F.in_pre[pc_] = use_pre; F.in_mv[pc_] = u.has_mv;
    vka_crumb_present(cb, CRP_STAGE, "frame generation input");
    if (warm) lsfg_chain_shared(F.chain, cb, count);
    vka_fgt_fg_mark(cb, k, 2);   // after the shared passes
    if (ng) lsfg_chain_generate(F.chain, cb, count, ng, in_order);
    vka_crumb_present(cb, CRP_STAGE, "frame generation passes");
    if (timed) T.write(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, T.qp, 2 * k + 1);
    vka_barrier(cb);   // the outputs for the presents after this
    // C's UI layer over the generated frames, and frame C again across a scene cut (DM_FG_CUT=repeat) or a change between pre-UI and post-UI input. Off: nothing recorded.
    // Failed for the UI layer or a repeat: the generated frames are not shown (vka_fgpost.h; the chain's work is recorded, its outputs are not presented)
    if (fgpost_needs_post(ng, use_pre, cutg, force)) {
        int ok = vka_fgui_post(cb, k, lsfg_chain_input(F.chain, count + 1), lsfg_chain_input(F.chain, count), F.out_view, ng, e.width, e.height, &u, use_pre, force, dch, count);
        if (!fgpost_keep(ng, use_pre, cutg, force, ok)) { ng = 0; pace_issued(0); }   // (as a still picture: the pacer counts nothing generated)
    }
    if (warm && F.probe_buf) {   // the still-picture check's probe, behind the barrier above (the shared passes wrote it)
        VkExtent2D pe; VkImage pimg = lsfg_chain_probe(F.chain, &pe);
        VkBufferImageCopy pc = {(VkDeviceSize)k * F.probe_stride, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {pe.width, pe.height, 1}};
        vk.vkCmdCopyImageToBuffer(cb, pimg, VK_IMAGE_LAYOUT_GENERAL, F.probe_buf, 1, &pc);
        VkMemoryBarrier hb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, NULL, 0, NULL);
        F.fr[k].probed = 1; F.fr[k].probe_count = count;
    }
    F.fr[k].timed = timed; F.fr[k].serial = in_order; F.fr[k].ng = ng; F.fr[k].flow = F.flow; F.fr[k].cgen = F.cgen;
    vka_fgt_fg_end(cb, k, (int)ng);
    vka_crumb_present(cb, CRP_GEN_END, "frame generation");   // not the present's end: its own copy follows
    vk.vkEndCommandBuffer(cb);
    VkPipelineStageFlags st = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo ti = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .waitSemaphoreValueCount = 1, .pWaitSemaphoreValues = &fence};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &ti, .waitSemaphoreCount = fence ? 1 : 0, .pWaitSemaphores = &V.tl, .pWaitDstStageMask = &st,
                       .commandBufferCount = 1, .pCommandBuffers = &cb};
    // The game frame done on the GPU before the submission, as vka_present.c present_one does before its copy (DM_VK_PRESENT_PREWAIT): a submission that waits for a
    // timeline value still pending is held in the driver (Turnip on KGSL emulates timeline semaphores), and the generated frames' copies and presents queued behind it
    // were shown by Android before the copies were done. On the AYN Thor's rotated main screen (Turnip, 60 Hz) the part of the swapchain image not yet written showed as
    // a dark vertical bar that moved from frame to frame; the frames themselves (DM_LSFG_DUMP) and a screen recording (composed later) were clean. Only a value already
    // handed to the queue is waited for (a later one is never waited for: the submission below would wait for a batch queued behind it), and never past a hang
    if (fence && !vka_hung() && VKA_ENV("DM_VK_PRESENT_PREWAIT", 1)) {
        VkResult vka_tl_wait(VkSemaphore s, uint64_t v, uint64_t timeout_ns);
        if (fence <= __atomic_load_n(&V.tl_queued, __ATOMIC_ACQUIRE)) vka_tl_wait(V.tl, fence, vka_hang_ns());
    }
    pthread_mutex_lock(&V.qmu);
    if (fence > V.tl_queued) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("frame generation waited for fence %llu, %llu is the last handed to the queue: waits for that", (unsigned long long)fence, (unsigned long long)V.tl_queued); fence = V.tl_queued; }
    VkResult r = vka_hung() ? VK_ERROR_DEVICE_LOST : vk.vkQueueSubmit(V.q, 1, &si, F.fr[k].fence); pthread_mutex_unlock(&V.qmu);
    if (r) { vk.vkDestroyFence(V.dev, F.fr[k].fence, NULL); VkFenceCreateInfo sfi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT}; vk.vkCreateFence(V.dev, &sfi, NULL, &F.fr[k].fence); vka_fgui_ndsr_unsent(k); vka_fgui_unpin(k); }   // (reset and never submitted: the slot's next wait would not end; nothing reads its snapshots)
    F.fr[k].held = im;   // the window texture stays alive until this submission is done
    if (r) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("frame generation submission %d", r); ng = 0; F.fr[k].timed = 0; F.fr[k].probed = 0; }
    { static int last, left; int d = VKA_ENV("DM_LSFG_DUMP", 0);   // (see fg_dump)
      if (d != last) { last = d; left = d > 0 ? d : 0; }
      if (left > 0 && ng) { left--; fg_dump(k, count, ng); } }
    for (size_t g = 0; g < ng; g++) gen[g] = F.out[g];
    double interval = pace_interval() > 0 ? pace_interval() : period;
    if (interval < period) interval = period;
    *hold = vka_fg_hold(interval, ng, rns);   // (vka_fg_pace.h: snapped to whole refreshes)
    F.prev_ng = ng;
    int st2 = ng ? 1 : 2;
    static int was_capped, was_still, was_fb;
    // Why nothing is generated, in the status the launcher shows ("waiting for a steady frame rate" covered every case before, also a game held under its floor for good)
    char idle[160] = "on, waiting for a steady frame rate";
    float base = pace_interval() > 0 ? 1.0f / (float)pace_interval() : 0;
    if (st2 == 2 && target > 0 && plan.warm && base > 0) {
        if (&nxhost_fps_decoupled && nxhost_fps_decoupled() && base < pace_floor())
            snprintf(idle, sizeof idle, "on, the game runs at %.0f fps, under the %.0f fps it is held to (DM_LSFG_MIN_FPS): generating would slow it", base, pace_floor());
        else if (base >= target * 0.95f) snprintf(idle, sizeof idle, "on, the game itself reaches the %d fps target", target);
    }
    static char last_idle[160];
    int idle_changed = st2 == 2 && strcmp(idle, last_idle);
    if (atomic_exchange(&g_state, st2) != st2 || (st2 == 2 && (capped != was_capped || still != was_still || idle_changed)) || fb != was_fb) {
        was_fb = fb; snprintf(last_idle, sizeof last_idle, "%s", idle);
        // The status line (the in-game panel) and the overlay (Overlay.java looks for "not generating (display at "): the cap leaves no generated frame at this refresh
        char why[96]; snprintf(why, sizeof why, "not generating (display at %.0f Hz): no refresh left for a generated frame", rns ? 1e9 / (double)rns : 0.0);
        { char b[340]; snprintf(b, sizeof b, "%s%s%s", fb ? fbt : "", F.mods.lsfg4 ? "LSFG 4.0, " : fb ? "using LSFG, " : "", st2 == 1 ? "generating" : still ? "on, the picture is still: nothing to generate" : capped ? why : idle); reason("%s", b); }
        { static double last; if (st2 == 2 && still && tnow - last >= 10.0) { last = tnow; VLOG("frame generation: the picture is still (%u identical game frames): not generating until it changes (at most a line in 10 s)", F.still + 1); } }
        static int ncap; if (st2 == 2 && capped && ncap++ < 4) VLOG("frame generation: not generating, the display runs at %.0f Hz: no refresh left for a generated frame (game frame period %.1f ms, measured %.1f ms)",
                                                      rns ? 1e9 / (double)rns : 0.0, period * 1e3, pace_interval() * 1e3);
        static int logged; if (st2 == 1 && !logged) { logged = 1; VLOG("frame generation: first %zu generated frame(s), game frame interval %.1f ms", ng, interval * 1e3); }
    }
    was_capped = st2 == 2 && capped; was_still = st2 == 2 && still;
    vka_fps_fg(st2, (int)ng + 1);
    return (int)ng;
}
static void lsfg_release(void) { if (F.chain) teardown(); }   // (the other engine picked)
static int lsfg_failed(void) { return F.state < 0; }
#else
static void lsfg_unpin_done(void) {}
static void lsfg_release(void) {}
static int lsfg_failed(void) { return 0; }
#endif

// ---------- Native FG (the motion-vector engine, vka_fgmv.c; MIT, in every build) ----------
// Its own command slots (NMV, the same count as LSFG's: the snapshot pins, vka_fgui.c / vka_fgmv.c, are keyed by the slot), its own pacer (vka_fgnpace.h). The other
// engine's slots are drained before a switch (lsfg_release / mv_release: the queue idle, every pin released), so the two never hold pins at once.
enum { NMV = 3 };
static struct {
    int used;                          // a frame went through here since the last release
    VkCommandPool pool; struct { VkCommandBuffer cb; VkFence fence; vka_img *held, *raw; } fr[NMV]; unsigned fi;
    vka_fgnpace pace; uint64_t count; uint32_t warm_streak; size_t prev_ng;
    double out_period, longer_since;   // the output period the window's frame rate is set for, and since when a longer one is wanted
    size_t fit_held, fit_pending; double fit_since; int fit_set;   // the refresh cap's held verdict (DM_LSFG_CAP_HOLD)
    int in_pre[2], in_mv[2]; uint64_t in_op[2];   // each input holds the picture without UI / its frame had DLSS motion vectors / its op pass (vka_fgmv.c ring number + 1)
} N;

// The snapshots and op slots each finished Native FG submission read (vka_fgui.c, vka_fgmv.c pins), released without waiting (vka_fg_unpin_done)
static void mv_unpin_done(void) {
    for (int i = 0; i < NMV; i++) if (N.fr[i].fence && vk.vkWaitForFences(V.dev, 1, &N.fr[i].fence, VK_TRUE, 0) == VK_SUCCESS) { vka_fgui_unpin((unsigned)i); vka_fgmv_unpin((unsigned)i, 0); }
}
// Frame generation off or LSFG picked: the slots drained (the queue idle, their pins and images released) and the pacing forgotten; the engine's images go in
// vka_fgmv_teardown
static void mv_release(void) {
    if (!N.used) return;
    vka_queue_idle();
    vka_fg_unpin_done();
    for (int i = 0; i < NMV; i++) {
        if (N.fr[i].held) { vka_tex_drop(N.fr[i].held); N.fr[i].held = NULL; }
        if (N.fr[i].raw) { vka_tex_drop(N.fr[i].raw); N.fr[i].raw = NULL; }
    }
    vka_fgnpace_reset(&N.pace); N.count = 0; N.warm_streak = 0; N.prev_ng = 0; N.out_period = 0; N.longer_since = 0;
    N.fit_set = 0; N.fit_since = 0;
    memset(N.in_pre, 0, sizeof N.in_pre); memset(N.in_mv, 0, sizeof N.in_mv); memset(N.in_op, 0, sizeof N.in_op);
    N.used = 0;
}

// One game frame with Native FG: one generated frame before it (vka_fgmv_gen), or the game frame shown again (no motion data, a cut, an input change). The steps are
// LSFG's (lsfg_frame) for one generated frame at the fixed rate: the window texture copied into the engine's input (or its picture without UI read in place), the
// refresh cap, one command buffer on the replay's queue behind the frame's own timeline value, each image held for an equal share of the game's frame interval
static int mv_frame(uint64_t serial, const int *crop, double period, uint64_t fence, int format, vka_img **gen, double *hold, double *out_period, double game_t, double acquire_wait, double game_wait) {
    N.used = 1;
    // The game's frame period is never shorter than the host's frame limit allows (hle_fpslock.c), as in lsfg_frame
    { int lim = &nxhost_fps_limit_get ? nxhost_fps_limit_get() : 0; if (lim > 0 && period < 1.0 / lim) period = 1.0 / lim; }
    // The window's frame rate: twice the game's (one generated frame), a shorter output period at once, a longer one only after it held for 2 s (as lsfg_frame)
    double want = period / 2, tnow = mono_s();
    if (N.out_period <= 0 || want < N.out_period - 1e-4) { N.out_period = want; N.longer_since = 0; }
    else if (want > N.out_period + 1e-4) { if (!N.longer_since) N.longer_since = tnow; else if (tnow - N.longer_since >= 2.0) { N.out_period = want; N.longer_since = 0; } }
    else N.longer_since = 0;
    *out_period = N.out_period;
    vka_img *im = vka_tex_acquire(serial);
    if (!im) return 0;
    vka_fgui_note_present(serial);   // DM_FG_UI_T2T_LOG
    int cx = 0, cy = 0, cw = (int)im->w, ch = (int)im->h;
    if (crop && crop[2] > 0 && crop[3] > 0) { cx = crop[0]; cy = crop[1]; cw = crop[2]; ch = crop[3]; }
    VkFormatProperties fp = {0}; vk.vkGetPhysicalDeviceFormatProperties(V.pd, im->f.vk, &fp);
    if (!im->inited || im->aspect != VK_IMAGE_ASPECT_COLOR_BIT || im->f.kind || im->samples != 1 || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) || cw <= 0 || ch <= 0) {
        VRED_ONCE("frame generation: window texture serial %llu (format %#x) cannot be copied into the chain: not generating", (unsigned long long)im->serial, im->d.format);
        vka_tex_drop(im); N.warm_streak = 0; atomic_store(&g_state, 2); vka_fps_fg(2, 1); return 0;
    }
    // A window texture over an image of another format: copied bit for bit into the RGBA8 input in its own format; any other format: no frame generated (as lsfg_frame)
    VkFormat wv = own_fmt(im, format, NULL);
    if (wv && (wv != VK_FORMAT_R8G8B8A8_UNORM || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT) || !(im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT))) {
        VRED_ONCE("frame generation: window texture serial %llu (NVN format %#x, VkFormat %d) shares an image of VkFormat %d (owner serial %llu) and cannot be copied into the chain in its own format: not generating",
                  (unsigned long long)serial, format, wv, im->f.vk, (unsigned long long)im->serial);
        vka_tex_drop(im); N.warm_streak = 0; atomic_store(&g_state, 2); vka_fps_fg(2, 1); return 0;
    }
    // An sRGB window texture: its encoded bytes copied through its UNORM twin, as lsfg_frame
    VkFormat raw_fmt = !wv ? raw_unorm_twin(im->f.vk) : im->f.vk;
    int normalize = raw_fmt != im->f.vk;
    if (normalize) {
        VkFormatProperties unorm = {0};
        vk.vkGetPhysicalDeviceFormatProperties(V.pd, raw_fmt, &unorm);
        VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT;
        if (!(im->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) || (unorm.optimalTilingFeatures & needed) != needed) {
            VRED_ONCE("frame generation: cannot normalize sRGB window format %d", im->f.vk);
            vka_tex_drop(im); N.warm_streak = 0; atomic_store(&g_state, 2); vka_fps_fg(2, 1); return 0;
        }
    }
    if (wv) { static int told; if (!told++) VLOG("frame generation: window texture serial %llu (NVN format %#x, VkFormat %d) shares an image of VkFormat %d (owner serial %llu): copied in its own format",
                                                (unsigned long long)serial, format, wv, im->f.vk, (unsigned long long)im->serial); }
    VkExtent2D e = {(uint32_t)cw, (uint32_t)ch};   // the crop's size: the engine reads the game's depth and motion vectors at it (no fit to the picture on screen)
    if (!vka_fgmv_setup(e.width, e.height)) { vka_tex_drop(im); N.warm_streak = 0; atomic_store(&g_state, 2); reason("%s", "on, the motion-vector engine's images could not be made"); vka_fps_fg(2, 1); return 0; }
    // The pacing (vka_fgnpace.h) from the game's side (DM_LSFG_PACE_GAME, live, on: the game frame's time, else the present's), as lsfg_frame
    uint64_t rns = VKA_ENV("DM_VK_FG_REFRESH_CAP", 1) ? vka_refresh_ns() : 0;
    int use_game_time = game_t > 0 && VKA_ENV("DM_LSFG_PACE_GAME", 1);
    vka_fgnpace_in pin = {use_game_time ? game_t : tnow, period, rns, N.prev_ng > 0, use_game_time ? acquire_wait : 0, game_wait, &nxhost_fps_decoupled && nxhost_fps_decoupled()};
    int plan = vka_fgnpace_plan(&N.pace, &pin);
    uint64_t count = N.count++;
    int warm = plan && count + 1 >= 2;
    N.warm_streak = warm ? N.warm_streak + 1 : 0;
    size_t ng = warm && N.warm_streak >= 2 ? 1 : 0;
    // The refresh cap and its held verdict (DM_VK_FG_REFRESH_CAP, DM_LSFG_CAP_HOLD), as lsfg_frame: no generated frame when the game's period leaves no refresh for it
    int capped = 0;
    if (ng && rns && period > 0) {
        double gp = N.pace.smoothed > period ? N.pace.smoothed : period;
        double n = gp * 1e9 / (double)rns;
        size_t fit_n = n < 1.9 ? 0 : (size_t)(n + 0.1) - 1;
        double hold_s = VKA_ENV("DM_LSFG_CAP_HOLD", 3000) / 1000.0;
        if (!N.fit_set || hold_s <= 0) { N.fit_set = 1; N.fit_held = N.fit_pending = fit_n; N.fit_since = 0; }
        else if (fit_n == N.fit_held) { N.fit_pending = fit_n; N.fit_since = 0; }
        else if (fit_n != N.fit_pending || !N.fit_since) { N.fit_pending = fit_n; N.fit_since = tnow; }
        else if (tnow - N.fit_since >= (fit_n < N.fit_held ? hold_s / 3 : hold_s)) { N.fit_held = fit_n; N.fit_since = 0; }
        fit_n = vka_fg_movie_fit(N.fit_held, rns, dm_movie_hz ? dm_movie_hz() : 0);
        if (ng > fit_n) { ng = fit_n; capped = 1; }
    }

    unsigned k = N.fi % NMV;
    if (!N.fr[k].cb) {
        if (!N.pool) { VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf}; vk.vkCreateCommandPool(V.dev, &pi, NULL, &N.pool); }
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = N.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
        vk.vkAllocateCommandBuffers(V.dev, &ai, &N.fr[k].cb); vk.vkCreateFence(V.dev, &fi, NULL, &N.fr[k].fence);
    }
    if (!fg_slot_ready(N.fr[k].fence)) { vka_tex_drop(im); return 0; }
    N.fi++;
    vka_fgt_fg_done(k);   // the slot's last timestamps
    vka_fgui_post_done(k);   // the slot's cut decision (DM_FG_CUT_LOG)
    vka_fgmv_done(k);   // the slot's timing
    if (N.fr[k].held) { vka_tex_drop(N.fr[k].held); N.fr[k].held = NULL; }
    int direct_raw = normalize && raw_fmt == VK_FORMAT_R8G8B8A8_UNORM;
    { static int last = -1, n; int path = normalize | direct_raw << 1 | (wv ? 8 : 0);   // which input copy this window takes (once a change, at most 8 lines)
      if (path != last && n < 8) { last = path; n++; VLOG("frame generation: window VkFormat %d: input %s (normalize %d, direct_raw %d, fit 0)", im->f.vk,
                                                       wv || direct_raw ? "copied bit for bit" : normalize ? "copied raw, then blitted" : "blitted", normalize, direct_raw); } }
    vk.vkResetFences(V.dev, 1, &N.fr[k].fence);
    VkCommandBuffer cb = N.fr[k].cb; vk.vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vk.vkBeginCommandBuffer(cb, &bi);
    vka_crumb_present(cb, CRP_START, "frame generation");   // DM_VK_CRUMBS>=1: the present's lane (vka_exec.c), as lsfg_frame
    vka_barrier(cb);   // the replay's writes to the window texture, and the presents still reading the outputs (earlier submissions)
    vka_fgt_fg_begin(cb, k);
    // DM_FG_UI=layer: the engine reads this frame's picture without UI (vka_fgui.c), when its frame has one of the input's size; it composites C's UI layer inside its own
    // resolve and shows the game frame again when it cannot (vka_fgmv_gen), so no readiness check of vka_fgui_post's applies here (vka_fgpost.h)
    vka_fgui_frame u; int ugot = vka_fgui_take(serial, &u, k);   // (pinned until this slot's fence)
    if (ugot && u.has_ui) vka_fgui_ndsr_layer(cb, k, im, cx, cy, cw, ch, &u);   // fg_ui_src ndsr: C's UI layer from its window image, before its first read (else no picture without UI)
    VkImage in_c = vka_fgmv_input(count);   // the input this frame is copied into
    int use_pre = fgpost_use_pre(ugot && u.has_ui && vka_fgui_layer() && u.w == e.width && u.h == e.height && !cx && !cy, 0, 0);
    VkImage dir = vka_fgmv_direct(count, k, &u, use_pre, (uint32_t)cw, (uint32_t)ch);   // the engine reads the snapshot in place: no copy
    if (dir) in_c = dir;
    else if (use_pre) {
        VkImageCopy c = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {u.w, u.h, 1}};
        vk.vkCmdCopyImage(cb, u.pre, VK_IMAGE_LAYOUT_GENERAL, in_c, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    } else if (wv || direct_raw) {   // same format layout and no scaling: one copy preserves the encoded bytes
        fg_copy_unorm(cb, im->img, in_c, cx, cy, cw, ch, 0);
    } else {
        VkImage src = im->img;
        // The raw image (an sRGB window texture that is not RGBA8): made where it is used, so its first layout change goes with its first copy (as lsfg_frame)
        if (normalize) {
            vka_img *raw = N.fr[k].raw; int init_raw = 0;
            if (raw && (raw->w != (uint32_t)cw || raw->h != (uint32_t)ch || raw->f.vk != raw_fmt)) { vka_tex_drop(raw); N.fr[k].raw = raw = NULL; }
            if (!raw) {
                N.fr[k].raw = raw = fg_image((VkExtent2D){(uint32_t)cw, (uint32_t)ch}, raw_fmt, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0x80 + (int)k, NULL);
                init_raw = 1;
            }
            if (raw) {
                src = raw->img;
                fg_copy_unorm(cb, im->img, src, cx, cy, cw, ch, init_raw);
                vka_barrier(cb);
                cx = cy = 0;
            } else VRED_ONCE("frame generation: the raw copy of sRGB window format %d could not be made: blitted with its colors decoded", im->f.vk);
        }
        VkImageBlit b = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{cx, cy, 0}, {cx + cw, cy + ch, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)e.width, (int32_t)e.height, 1}}};
        vk.vkCmdBlitImage(cb, src, VK_IMAGE_LAYOUT_GENERAL, in_c, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_NEAREST);
    }
    vka_fgt_fg_mark(cb, k, 1);   // after the copy (DM_VK_FG_GPUTIME_SPLIT)
    int pa = (int)((count + 1) & 1), pc_ = (int)(count & 1), force = count >= 1 && N.in_pre[pa] != use_pre, dch = count >= 1 && N.in_mv[pa] != u.has_mv;
    N.in_pre[pc_] = use_pre; N.in_mv[pc_] = u.has_mv;
    uint64_t opq_a = N.in_op[pa]; N.in_op[pc_] = u.op_q;   // each input's op pass
    vka_crumb_present(cb, CRP_STAGE, "frame generation input");
    vka_fgt_fg_mark(cb, k, 2);
    // The generated frame (or C again: no motion data, a cut, an input change), C's UI layer over it
    if (ng && !vka_fgmv_gen(cb, k, count, ng, &u, use_pre, opq_a, N.in_pre[pa], force, dch)) ng = 0;
    vka_crumb_present(cb, CRP_STAGE, "frame generation passes");
    vka_fgt_fg_end(cb, k, (int)ng);
    vka_crumb_present(cb, CRP_GEN_END, "frame generation");   // not the present's end: its own copy follows
    vk.vkEndCommandBuffer(cb);
    VkPipelineStageFlags st = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo ti = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .waitSemaphoreValueCount = 1, .pWaitSemaphoreValues = &fence};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &ti, .waitSemaphoreCount = fence ? 1 : 0, .pWaitSemaphores = &V.tl, .pWaitDstStageMask = &st,
                       .commandBufferCount = 1, .pCommandBuffers = &cb};
    // The game frame done on the GPU before the submission (DM_VK_PRESENT_PREWAIT), and never a wait for a value not yet handed to the queue, as lsfg_frame
    if (fence && !vka_hung() && VKA_ENV("DM_VK_PRESENT_PREWAIT", 1)) {
        VkResult vka_tl_wait(VkSemaphore s, uint64_t v, uint64_t timeout_ns);
        if (fence <= __atomic_load_n(&V.tl_queued, __ATOMIC_ACQUIRE)) vka_tl_wait(V.tl, fence, vka_hang_ns());
    }
    pthread_mutex_lock(&V.qmu);
    if (fence > V.tl_queued) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 4) VRED("frame generation waited for fence %llu, %llu is the last handed to the queue: waits for that", (unsigned long long)fence, (unsigned long long)V.tl_queued); fence = V.tl_queued; }
    VkResult r = vka_hung() ? VK_ERROR_DEVICE_LOST : vk.vkQueueSubmit(V.q, 1, &si, N.fr[k].fence); pthread_mutex_unlock(&V.qmu);
    if (r) { vk.vkDestroyFence(V.dev, N.fr[k].fence, NULL); VkFenceCreateInfo sfi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT}; vk.vkCreateFence(V.dev, &sfi, NULL, &N.fr[k].fence); vka_fgui_ndsr_unsent(k); vka_fgui_unpin(k); vka_fgmv_unpin(k, 0); }   // (reset and never submitted: the slot's next wait would not end; nothing reads its snapshots)
    N.fr[k].held = im;   // the window texture stays alive until this submission is done
    if (r) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("frame generation submission %d", r); ng = 0; }
    for (size_t g = 0; g < ng; g++) gen[g] = vka_fgmv_out((int)g);
    double interval = N.pace.smoothed > 0 ? N.pace.smoothed : period;
    if (interval < period) interval = period;
    *hold = vka_fgnpace_hold(interval, ng, rns);   // (snapped to whole refreshes)
    N.prev_ng = ng;
    int st2 = ng ? 1 : 2;
    static int was_capped, mvwhy;
    char mvr[300] = ""; int mw = st2 == 1 ? vka_fgmv_status(mvr, sizeof mvr) : 0;   // why its last pair showed the game frame again
    if (mw != mvwhy) { mvwhy = mw; char b[340]; snprintf(b, sizeof b, "generating (Native FG)%s%s", mw ? ", showing the game frame again: " : "", mw ? mvr : ""); reason("%s", b); }
    if (atomic_exchange(&g_state, st2) != st2 || (st2 == 2 && capped != was_capped)) {
        // The status line (the in-game panel) and the overlay (Overlay.java looks for "not generating (display at "): the cap leaves no generated frame at this refresh
        char why[96]; snprintf(why, sizeof why, "not generating (display at %.0f Hz): no refresh left for a generated frame", rns ? 1e9 / (double)rns : 0.0);
        char b[340];
        if (st2 == 1) snprintf(b, sizeof b, "generating (Native FG)%s%s", mw ? ", showing the game frame again: " : "", mw ? mvr : "");
        else snprintf(b, sizeof b, "%s", capped ? why : "on, waiting for a steady frame rate");
        reason("%s", b);
        static int ncap; if (st2 == 2 && capped && ncap++ < 4) VLOG("frame generation: not generating, the display runs at %.0f Hz: no refresh left for a generated frame (game frame period %.1f ms, measured %.1f ms)",
                                                      rns ? 1e9 / (double)rns : 0.0, period * 1e3, N.pace.smoothed * 1e3);
        static int logged; if (st2 == 1 && !logged) { logged = 1; VLOG("frame generation: first %zu generated frame(s), game frame interval %.1f ms (Native FG)", ng, interval * 1e3); }
    }
    was_capped = st2 == 2 && capped;
    vka_fps_fg(st2, (int)ng + 1);
    return (int)ng;
}

// ---------- Both engines: the present's two calls ----------
// The snapshots and op slots each finished submission read (vka_fgui.c, vka_fgmv.c pins), released without waiting: at the start of every frame and after the queue went idle
void vka_fg_unpin_done(void) {
    if (!vka_fgui_pinned() && !vka_fgmv_pinned()) return;
    mv_unpin_done(); lsfg_unpin_done();
}
int vka_fg_frame(struct vka_pair *pair, uint64_t serial, const int *crop, double period, uint64_t fence, int format, vka_img **gen, double *hold, double *out_period, double game_t, double acquire_wait, double game_wait) {
    settings_init();
    *hold = 0; *out_period = 0;
    vka_fg_unpin_done();   // (before any return below)
    // After a GPU hang (vka_dev.c) nothing more goes to the queue, as in the present: the fence of a submission behind the hang is never signalled, and the wait for it
    // below had no end (the present thread never came back, and the host's exit after the hang ran into its time limit)
    if (vka_hung()) return 0;
    int on = atomic_load(&g_on) > 0, mult = atomic_load(&g_mult), target = atomic_load(&g_target), flow = atomic_load(&g_flow);
#ifdef NX_LSFG
    static int prev_npu;
    int npu = on && DM_GAME_VELA_FG ? VKA_ENV("DM_VELA_FG", 0) : 0;
    // Old live overrides used IDs 2 through 6 for other Vela presets.
    if (npu >= 2 && npu <= 6) npu = VELA_FG_MLFI_FG2;
    if (npu != VELA_FG_OFF && npu != VELA_FG_MLFI_FG2) {
        prev_npu = VELA_FG_OFF;
        vka_fps_npu_fg(0); vka_fps_fg(-1, 1);
        reason("%s", "Unknown Vela model"); atomic_store(&g_state, -1); return 0;
    }
    int changed = npu != prev_npu;
    prev_npu = npu;
    vka_fps_npu_fg(npu);
    if (npu) {
        // Drain the previous engine's slots and pins before handing the window to Vela.
        lsfg_release(); mv_release(); vka_fgmv_teardown();
        return vela_fg(pair, changed, serial, format, crop, period, fence, gen, hold, out_period, game_t);
    }
#endif
    if (!on) {
        int was = N.used; lsfg_release(); mv_release(); vka_fgmv_teardown();
        if (was) VLOG("frame generation off");
        if (!lsfg_failed()) { atomic_store(&g_state, 0); reason("%s", "off"); }
        vka_fps_fg(lsfg_failed() ? -1 : 0, 1);
        return 0;
    }
    // DM_FG_ENGINE=mv (or Native FG on a game with the fg_mv row): our own motion-vector generator (vka_fgmv.c) in LSFG's place, without the DLL; its self-test failing
    // keeps LSFG where the build has LSFG (without it: "not in this build" below, frame generation off). The other engine's slots are drained first
    int mv = vka_fgmv_engine();
    vka_fgmv_replay_poll();
    if (mv) { lsfg_release(); return mv_frame(serial, crop, period, fence, format, gen, hold, out_period, game_t, acquire_wait, game_wait); }
    mv_release(); vka_fgmv_teardown();
#ifdef NX_LSFG
    return lsfg_frame(serial, crop, period, fence, format, gen, hold, out_period, game_t, acquire_wait, game_wait, mult, target, flow);
#else
    (void)serial; (void)crop; (void)period; (void)fence; (void)format; (void)gen; (void)game_t; (void)acquire_wait; (void)game_wait; (void)mult; (void)target; (void)flow;
    atomic_store(&g_state, -1);
    const char *fbt = fb_text(); reason(fbt ? "%sLSFG is not in this build (built without NX_LSFG)" : "%snot in this build (built without NX_LSFG)", fbt ? fbt : "");
    vka_fps_fg(-1, 1);
    return 0;
#endif
}
#endif
