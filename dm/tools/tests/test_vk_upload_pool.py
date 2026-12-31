"""Exercise the actual texture upload worker pool with a fake row decoder."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


class UploadPool(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
    def test_alternating_batches(self):
        src = (Path(__file__).resolve().parents[3] / 'dm/gfx/vk_android/vka_tex.c').read_text()
        code = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <sched.h>
#define VKA_ENV(k, v) 4
#define pthread_setname_np(...)
#define vka_fp_host(...)
typedef int nvn_texdesc;
static int nvn_deswizzle_rows(const int *d, unsigned lv, unsigned ly, const uint8_t *src,
                              uint8_t *dst, size_t pitch, unsigned y, unsigned end) {
    if (!(y % 5)) sched_yield();
    assert(y < pitch);
    assert(atomic_fetch_add((_Atomic unsigned *)dst + y, 1) == 0);
    return y == 9;
}
''' + src[src.index('typedef struct { const nvn_texdesc *d; const uint8_t *src; uint8_t *dst; size_t pitch;'):
          src.index('// The block-linear pieces of a texture')] + r'''
int main(void) {
    for (unsigned pass = 0; pass < 2000; ++pass) {
        unsigned n = pass % 2 ? 2 : 257;
        up_part *parts = calloc(n, sizeof *parts);
        _Atomic unsigned *hits = calloc(n, sizeof *hits);
        _Atomic uint32_t pending = n;
        _Atomic int bad = 0;
        for (unsigned i = 0; i < n; ++i)
            parts[i] = (up_part){.dst = (uint8_t *)hits, .pitch = n, .y0 = i, .bad = &bad,
                                .pending = pass & 2 ? &pending : NULL};
        assert(up_start(parts, n));
        assert(!up_start(parts, n));
        up_join(n);
        assert(pending == (pass & 2 ? 0 : n));
        assert(bad == (n > 9));
        for (unsigned i = 0; i < n; ++i) assert(hits[i] == 1);
        free(parts);
        free(hits);
    }
}
'''
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'pool'
            subprocess.run(['cc', '-std=c11', '-O1', '-pthread', '-fsanitize=address,undefined',
                            '-x', 'c', '-', '-o', str(exe)], input=code, text=True, check=True)
            subprocess.run([str(exe)], check=True, timeout=30)
