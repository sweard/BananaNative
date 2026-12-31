"""Exercise the Vulkan pool retirement path with a moving submission timeline."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

VK = Path(__file__).resolve().parents[2] / "gfx/vk_android"


class SubmissionFences(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cc"), "needs a C compiler")
    def test_release_during_synchronous_finalization(self):
        src = (VK / "vka_mem.c").read_text()
        release = src.split("int vka_mem_release(", 1)[1].split("\n}", 1)[0]
        pending = src.split("static struct { uintptr_t lo, hi; } *g_pend;", 1)[1].split("// Caller holds g_pl", 1)[0]
        wait = src.split("static void pend_wait_range(uintptr_t lo, uintptr_t hi) {", 1)[1].split("\n}", 1)[0]
        code = r"""
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>
static pthread_mutex_t g_pl = PTHREAD_MUTEX_INITIALIZER;
static pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
static struct { uintptr_t lo, hi; } g_pend[] = {{10,20}};
""" + pending + r"""
static int waits;
static void complete(pthread_cond_t *cv, pthread_mutex_t *mu) {
    assert(cv == &g_pendcv && mu == &g_pendmu);
    assert(!pthread_mutex_trylock(&g_pl));
    assert(!pthread_rwlock_trywrlock(&g_rw));
    pthread_rwlock_unlock(&g_rw);
    pthread_mutex_unlock(&g_pl);
    waits++;
    g_npend = 0;
}
#define pthread_cond_wait complete
static void pend_wait_range(uintptr_t lo, uintptr_t hi) {
""" + wait + r"""
}
typedef int segvec;
static int g_nsg;
static struct { uintptr_t lo, hi; } g_sg[1];
#define vka_ok() 1
#define sg_find(lo) (-1)
#define VRED(...) assert(0)
#define detach(...) 0
#define seal_detached(v) ((void)0)
#define unplace_all(v) ((void)0)
#define lazy_release_note(lo,hi) assert(!pend_overlaps(lo,hi))
#define fb_gone(lo,hi,back) assert(!pend_overlaps(lo,hi))
int vka_mem_release(""" + release + r"""
}
int main(void) {
    // A finalizer has detached its only segment and dropped the table locks.
    g_npend = 1;
    assert(!vka_mem_release(0,10) && !vka_mem_release(20,30) && waits == 0);
    assert(!vka_mem_release(19,30) && waits == 1);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "release"
            subprocess.run(["cc", "-std=gnu11", "-pthread", "-x", "c", "-", "-o", str(exe)],
                           input=code, text=True, check=True)
            subprocess.run([str(exe)], check=True)

    @unittest.skipUnless(shutil.which("cc"), "needs a C compiler")
    def test_detached_batch(self):
        src = (VK / "vka_mem.c").read_text()
        batch = src[src.index("static void seal_detached("):src.index("// The segments one pool holds")]
        queue = src[src.index("void mtl_pool_del("):]
        self.assertLess(queue.index("seal_detached(&v)"), queue.index("giveback_queue(&v"))
        code = r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
typedef struct { uintptr_t lo, hi; } seg_t;
typedef struct { seg_t *s; int n, cap; uint64_t fence; } segvec;
static struct { _Atomic uint64_t gb_fence_ns; } g_pg;
static int worker, success, waits, releases, pending;
static uint64_t last, target;
static int vka_worker_on(void) { return worker; }
static uint64_t vka_fence_last(void) { return last; }
static uint64_t mono_ns(void) { return 1; }
static uint64_t vka_hang_ns(void) { return 10; }
static int vka_wait_done(uint64_t f, uint64_t timeout) {
    assert(timeout == 10 && f == (worker ? 7 : last));
    target = f;
    waits++;
    return success;
}
static void unplace(seg_t *s, int waited, uint64_t fence) {
    assert(s && waits && waited == success && fence == target);
    releases++;
    last++;
}
static void pend_done(uintptr_t lo, uintptr_t hi) {
    assert(releases == ++pending);
}
""" + batch + r"""
int main(void) {
    for (worker = 0; worker <= 1; worker++) for (success = 0; success <= 1; success++) {
        last = 7;
        waits = releases = pending = 0;
        segvec v = {.n=3, .s=calloc(3, sizeof(seg_t))};
        seal_detached(&v);
        last = 21;  // unrelated work queued before cleanup starts
        unplace_all(&v);
        unplace_all(&v);  // empty batch
        assert(!v.s && !v.n && pending == 3 && waits == (worker ? 1 : 3));
    }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "batch"
            subprocess.run(["cc", "-std=c11", "-fsanitize=address,undefined", "-x", "c",
                            "-", "-o", str(exe)], input=code, text=True, check=True)
            subprocess.run([str(exe)], check=True)

    def test_prepare_uses_reservation_before_first_handle(self):
        worker = (VK / "vka_worker.c").read_text()
        for arg in ("s->fence", "j.fence", "0"):
            self.assertIn(f"vka_rp_sub_begin({arg})", worker)
        begin = (VK / "vka_exec.c").read_text().split("void vka_rp_sub_begin(", 1)[1].split("\n}", 1)[0]
        self.assertLess(begin.index("g_cur_fence = reserved"), begin.index("vka_tex_prepare("))
        self.assertIn("vka_tex_prepare(g_cb, vka_exec_cur_fence(), cont)", begin)
        prepare = (VK / "vka_tex.c").read_text().split("void vka_tex_prepare(", 1)[1]
        self.assertLess(prepare.index("g_tex_fence = fence"), prepare.index("if (continuation) return"))
        self.assertLess(prepare.index("if (continuation) return"), prepare.index("nvn_pool_use(1)"))
