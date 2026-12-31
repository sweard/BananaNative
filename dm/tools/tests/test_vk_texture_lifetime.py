"""Interleave NVN texture finalization with a Vulkan descriptor lookup under the texture lock."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

TEX = Path(__file__).resolve().parents[3] / 'dm/gfx/vk_android/vka_tex.c'


class TextureLifetime(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
    def test_overlay_cannot_certify_cpu_edges(self):
        src = TEX.read_text()
        code = r'''
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#define VLOG(...)
#define getpagesize() 4096
#define nvn_dirty_block_bytes() 4096
#define dm_guest_unmapped(a,b) 0
#define nvn_dirty_since_span(a,b,c,d) 0
#define nvn_dirty_now() 1
#define nvn_dirty_protect(a,b)
#define vka_nan_on() 0
#define mem_hash(a,b) 0
#define vka_fence_last() 0
#define unmapped_content(t) NULL
typedef int VkCommandBuffer;
typedef struct { size_t size; } layout;
typedef struct { uint8_t *mem; layout L; } tex_t;
typedef struct {
    uint8_t *mem, *snap;
    layout L;
    int span, edged, vpool, gpu_owned, gw_seen, hash, head, up_fence;
    uint64_t stamp, edge_h[2];
} vka_img;
static int overlay, gpu, g_gw_over;
static uint8_t *gw_content(uint8_t *mem, size_t n, int *seen) {
    return overlay ? memset(malloc(n), 'B', n) : NULL;
}
static void upload(vka_img *im, const tex_t *t, int cb) { gpu = *t->mem; }
''' + src[src.index('static uint64_t ft_hash('):src.index('static void upload_fill(', src.index('static void upload_tracked('))] + r'''
int main(void) {
    uint8_t page[16] = {'A'};
    tex_t t = {page, {1}};
    vka_img im = {.mem = page, .span = 1, .L = {1}};
    upload_tracked(&im, &t, 0);
    page[1] = 'Z';
    assert(gpu == 'A' && img_edges_clean(&im));
    overlay = 1;
    upload_tracked(&im, &t, 0);
    assert(gpu == 'B' && !img_edges_clean(&im));
    overlay = 0;
    page[0] = 'A';
    if (!img_edges_clean(&im)) upload_tracked(&im, &t, 0);
    assert(gpu == 'A' && img_edges_clean(&im));
    im.gpu_owned = 1;
    img_edges_take(&im);
    assert(!im.edged);
}
'''
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'edges'
            subprocess.run(['cc', '-std=c11', '-x', 'c', '-', '-o', str(exe)], input=code, text=True, check=True)
            subprocess.run([str(exe)], check=True)

    @unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
    def test_finalize_during_view(self):
        src = TEX.read_text()

        def through(start, last):
            a = src.index(start)
            return src[a:src.index('\n}', src.index(last, a)) + 2]

        # Run the actual reference and parking code. Record destruction in place of queueing a GPU callback.
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stddef.h>
typedef struct vka_img {
    int refs, holds, gpu_owned, mem, is_video, soft, nkids, smap_n;
    uint64_t bytes, soft_saved, last_fence, last_frame;
    struct vka_img *par, *zold;
} vka_img;
static int g_nbig, g_soft_n, destroyed, keep = -1;
static uint64_t g_img_bytes, g_soft_bytes, retired;
static _Atomic uint32_t g_tgen;
static vka_img *g_big[1], *g_lrz_prev;
#define VKA_ENV(key, fallback) keep
static uint64_t vka_frame(void) { return 10; }
static uint64_t vka_fence_last(void) { return 20; }
static void map_del_im(vka_img *im) { assert(!im->smap_n); }
static void live_del(vka_img *im) { assert(!im->holds); }
static void img_destroy(void *p) { assert(p); destroyed++; }
static void vka_after(uint64_t f, void (*fn)(void *), void *p) { retired = f; fn(p); }
''' + '\n'.join([
            through('static _Thread_local uint64_t g_tex_fence', 'static void touch_fence_locked('),
            through('static inline void im_unhold_locked(', 'im->zold = NULL'),
            through('enum { PARK_N', 'static void park_expire('),
            through('static void hold_view_locked(', 'im->holds++'),
            through('static void release_view_locked(', 'im_unhold_locked(im)'),
        ]) + r'''
static void finalize(vka_img *im) {
    --im->smap_n;
    g_park_ok = 1;
    unref_locked(im);
    g_park_ok = 0;
}
int main(void) {
    vka_img im = {.refs=1, .smap_n=1, .gpu_owned=1, .mem=1};
    hold_view_locked(&im, 24);
    finalize(&im);
    release_view_locked(&im);
    assert(!destroyed && !im.holds && im.refs == 1 && g_npark == 1);
    assert(park_del(&im));  // same storage and shape, next draw takes the parked reference
    im.smap_n = 1;
    hold_view_locked(&im, 22);
    hold_view_locked(&im, 23);
    finalize(&im);
    assert(im.refs == 3 && im.holds == 2 && g_npark == 1);
    park_expire(12);
    assert(!g_npark && im.refs == 2 && !destroyed);
    release_view_locked(&im);
    assert(im.refs == 1 && !destroyed);
    release_view_locked(&im);
    assert(destroyed == 1 && retired == 24);

    vka_img shared = {.refs=2, .smap_n=2, .gpu_owned=1, .mem=1};
    hold_view_locked(&shared, 25);
    finalize(&shared);
    assert(!g_npark && shared.refs == 2);
    keep = 0;
    finalize(&shared);
    assert(!g_npark && shared.refs == 1);
    release_view_locked(&shared);
    assert(destroyed == 2 && retired == 25);

    // A burst of Finalize calls fills the reuse list during a change of render resolution.
    keep = -1;
    vka_img targets[35];
    for (int i = 0; i < 35; i++) {
        targets[i] = (vka_img){.refs=1, .smap_n=1, .gpu_owned=1, .mem=1, .last_frame=i == 34 ? 9 : 10};
        finalize(&targets[i]);
    }
    assert(g_npark == 34 && destroyed == 3);  // the older target did not displace a current one
    park_expire(10);
    assert(g_npark == 34 && park_del(&targets[32]));
    assert(targets[32].refs == 1);  // reuse for sampling in the same frame
    park_expire(11);
    assert(g_npark == 32 && destroyed == 4 && !targets[33].refs);
    park_expire(12);
    assert(!g_npark && destroyed == 36);
    unref_locked(&targets[32]);
    assert(destroyed == 37);

    // Re-upload without binding a view, then finalize before encoding.
    vka_img upload = {.refs=1, .smap_n=1, .last_fence=14};
    g_tex_fence = 25;
    touch_fence_locked(&upload);
    g_tex_fence = 21;
    touch_fence_locked(&upload);
    finalize(&upload);
    assert(destroyed == 38 && retired == 25);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'lifetime'
            subprocess.run(['cc', '-std=c11', '-O1', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                            '-x', 'c', '-', '-o', str(exe)], input=code, text=True, check=True)
            subprocess.run([str(exe)], check=True)
