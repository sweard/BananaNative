"""The replay worker's diagnostic filters and last successful compute layout."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


class Dispatch(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_live_controls_and_layout_identity(self):
        path = Path(__file__).resolve().parents[3] / 'dm/gfx/vk_android/vka_draw.c'
        src = path.read_text(encoding='utf-8')
        filters = src[src.index('static int dispatch_skip('):src.index('void vka_dispatch(')]
        start = src.index('static vka_shader *last_cs;')
        layout = src[start:src.index('if (vka_nan_on())', start)]
        fixture = r"""
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef struct { uint64_t key; } vka_shader;
typedef struct { const vka_shader *cs; } vka_layout;
static struct { int cs_lookups, cs_hits; } cost, *g_cost = &cost;
static _Atomic uint32_t vka_env_gen = 1;
enum { VKAP_BASELINE, VKAP_COMPUTE, VKAP_COMBINED };
static int g_replay_variant;
static int reads, lookups, fail;
static const char *range_value, *keys_value;
static const char *control(const char *name) {
    reads++;
    return !strcmp(name, "DM_VK_DISPATCH_SKIP") ? range_value : keys_value;
}
#define VKA_ENV_STR control
#define VKA_ENV(k, d) (d)
#define vka_is_ndve_key(k) 0
#define vka_cap_dry() 0
#define bisect_drop(sh) 0
@FILTERS@
static int vka_layout_of(vka_shader **sh, int compute, vka_layout *out) {
    assert(compute);
    lookups++;
    out->cs = sh[5];
    return !fail;
}
#define SKIP(msg) return NULL
static const vka_shader *resolve(vka_shader **sh) {
    @LAYOUT@
    return lay.cs;
}
int main(int argc, char **argv) {
    assert(argc == 2);
    g_replay_variant = atoi(argv[1]);
    vka_shader a = {0xab}, b = {0xab}, *sh[8] = {[5] = &a};
    for (int i = 0; i < 366; i++) {
        assert(!dispatch_skip(i, sh));
        assert(resolve(sh) == &a);
    }
    if (g_replay_variant == VKAP_BASELINE) {
        assert(reads == 732 && lookups == 366 && cost.cs_lookups == 366 && !cost.cs_hits);
    } else assert(reads == 2 && lookups == 1 && cost.cs_lookups == 366 && cost.cs_hits == 365);
    range_value = "3,5"; vka_env_gen++;
    assert(!dispatch_skip(2, sh) && dispatch_skip(3, sh) && dispatch_skip(5, sh) && !dispatch_skip(6, sh));
    range_value = "9"; vka_env_gen++;
    assert(!dispatch_skip(5, sh) && dispatch_skip(10, sh));
    range_value = NULL; keys_value = "aa,ab"; vka_env_gen++;
    assert(dispatch_skip(1, sh));
    keys_value = NULL; vka_env_gen++;
    assert(!dispatch_skip(10, sh));

    // The same hash can name different shader objects. A failed lookup must
    // neither replace the working layout nor prevent a later retry.
    sh[5] = &b; fail = 1;
    assert(!resolve(sh));
    sh[5] = &a;
    // With the provider still failing only a cached lookup can succeed.
    assert(resolve(sh) == (g_replay_variant ? &a : NULL));
    assert(lookups == (g_replay_variant ? 2 : 368));
    sh[5] = &b; fail = 0; g_cost = NULL;
    assert(resolve(sh) == &b && resolve(sh) == &b && lookups == (g_replay_variant ? 3 : 370));
    assert(cost.cs_lookups == 368 && cost.cs_hits == (g_replay_variant ? 366 : 0));
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as d:
            source, exe = Path(d) / 'dispatch.c', Path(d) / 'dispatch'
            source.write_text(fixture.replace('@FILTERS@', filters).replace('@LAYOUT@', layout), encoding='utf-8')
            subprocess.run(['cc', '-std=c11', '-O2', str(source), '-o', str(exe)], check=True)
            for variant in ('0', '1', '2'):
                with self.subTest(variant=variant):
                    subprocess.run([str(exe), variant], check=True)
