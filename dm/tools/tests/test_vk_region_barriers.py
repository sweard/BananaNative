"""Check the region copy drain's transfer dependencies without a Vulkan driver."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


class RegionBarriers(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cc"), "needs a C compiler")
    def test_transfer_order(self):
        src = (Path(__file__).resolve().parents[2] / "gfx/vk_android/vka_tex.c").read_text()
        src = src.replace("if (!a->copied", "comparisons++; if (!a->copied")
        start = src.rindex("typedef struct {", 0, src.index("} tex_region_write_t;"))
        code = """
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <stdlib.h>
typedef int vka_img;
static unsigned comparisons;
""" + src[start:src.index("static tex_region_write_t *g_reg_writes;", start)] + """
int main(void) {
    vka_img im[2];
    tex_region_write_t w[128] = {0};
    int barriers = 0;
    for (int i = 0; i < 128; i++) {
        w[i] = (tex_region_write_t){.im=im, .x=i%64, .w=1, .h=1, .copied=1};
    }
    reg_index ix = reg_begin(128);
    for (int i = 0; i < 128; i++) barriers += reg_needs_barrier(&ix, w, i);
    assert(ix.head && barriers == 1 && ix.first == 64);
    free(ix.head);
    tex_region_write_t *many = calloc(16384, sizeof *many);
    for (int i = 0; i < 16384; i++)
        many[i] = (tex_region_write_t){.im=im, .x=i%128, .y=i/128, .w=1, .h=1, .copied=1};
    ix = reg_begin(16384);
    for (int i = 0; i < 16384; i++) assert(!reg_needs_barrier(&ix, many, i));
    free(ix.head);
    assert(comparisons > 0 && comparisons < 10 * 16384);
    many[16383].x = 1024;
    many[16383].w = many[16383].h = 128;
    comparisons = 0;
    ix = reg_begin(16384);
    for (int i = 0; i < 16384; i++) assert(!reg_needs_barrier(&ix, many, i));
    assert(comparisons < 10 * 16384);
    free(ix.head);
    many[16383].x = 0;
    ix = reg_begin(16384);
    for (int i = 0; i < 16384; i++) assert(reg_needs_barrier(&ix, many, i) == (i == 16383));
    free(ix.head);
    ix = (reg_index){0};   // no scratch storage for the index
    int conservative = 0;
    for (int i = 0; i < 16384; i++) conservative += reg_needs_barrier(&ix, many, i);
    assert(conservative > 0 && conservative < 150);
    free(many);
    uint32_t seed = 12;
    for (int trial = 0; trial < 500; trial++) {
        int epoch[128], current = 0;
        unsigned mask = trial & 2 ? 255 : 15;
        for (int i = 0; i < 128; i++) {
            seed = seed * 1664525u + 1013904223u;
            w[i] = (tex_region_write_t){.im=im+(seed>>31), .level=seed>>30&1,
                .layer=seed>>29&1, .x=seed>>12&mask, .y=seed>>18&mask,
                .w=1+(seed>>4&7), .h=1+(seed>>8&7), .copied=!!(seed&3)};
            w[i].z = (seed >> 9) & 1;
            if (i < 4) w[i].w = 300;
            if (i >= 100 && i < 104) w[i].h = 300;
        }
        ix = trial % 2 ? reg_begin(128) : (reg_index){0};
        for (int i = 0; i < 128; i++) {
            if (w[i].copied) current += reg_needs_barrier(&ix, w, i);
            epoch[i] = current;
            for (int j = 0; j < i; j++)
                if (w[i].copied && reg_write_overlap(&w[j], &w[i])) assert(epoch[j] < epoch[i]);
        }
        free(ix.head);
    }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "regions"
            subprocess.run(["cc", "-std=c11", "-fsanitize=address,undefined", "-x", "c",
                            "-", "-o", str(exe)], input=code, text=True, check=True)
            subprocess.run([str(exe)], check=True)
