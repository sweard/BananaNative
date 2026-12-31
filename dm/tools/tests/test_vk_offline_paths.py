"""Exercise host-side replay and archive paths on synthetic inputs."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

DM = Path(__file__).resolve().parents[2]
VK = DM / "gfx/vk_android"


def function(source, name):
    start = source.index(name)
    return source[start:source.index("\n}", start) + 2]


@unittest.skipUnless(shutil.which("cc"), "needs a C compiler")
class OfflinePaths(unittest.TestCase):
    def run_c(self, code):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "check"
            subprocess.run(["cc", "-O2", "-std=c11", "-I", VK, "-I", DM / "third_party/vulkan-headers/include",
                            "-x", "c", "-", "-o", exe], input="""
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
""" + code, text=True, check=True)
            subprocess.run([exe], check=True)

    def test_sdk_zero_and_missing(self):
        src = (DM / "host/loader.c").read_text()
        for version, expected in [("0_12_17", 0), ("Generic_20_5", 20), ("", -1), ("99999999999", -1)]:
            self.run_c("""
#include <limits.h>
#include <strings.h>
static const char *find_bytes(const char *p, size_t n, const char *s, size_t len) {
    for (; n >= len; p++, n--) if (!memcmp(p, s, len)) return p;
    return NULL;
}
#define memmem find_bytes
typedef struct { const char *base; int ro_off, key_page_off; } module_t;
static int logs, scans;
#define LOG(...) (++logs)
static int dm_sdk_modules(module_t **ms, int n) {
    static char data[] = "NintendoSDK_nnSdk-""" + version + """";
    static module_t module = {data, 0, sizeof(data)-1};
    scans++;
    ms[0] = &module;
    return 1;
}
""" + function(src, "int dm_sdk_major(void)") + """
int main(void) {
    int major = dm_sdk_major();
    assert(major == """ + str(expected) + """ && dm_sdk_major() == major);
    assert(logs == 1 && scans == 1);
}
""")

    def test_partial_upload_during_fence_completion(self):
        src = (VK / "vka_tex.c").read_text()
        self.run_c("""
#include "vka_gw_index.h"
typedef struct { int vpool; uint64_t gw_seen; } vka_img;
typedef struct { void *mem; struct { uint64_t size; } L; } tex_t;
static gw_index g_gwix;
static gw_t g_gw[] = {{.lo=100, .hi=104, .seq=7, .kind=GW_FILL, .fence=9}};
static int g_ngw = 1, done = 8, hole;
#define vka_done() done
#define dm_guest_unmapped(a,n) hole
""" + function(src, "static int partial_source(") + """
int main(void) {
    tex_t t = {(void *)100, {8192}};
    vka_img im = {.gw_seen=6};
    uint64_t seen;
    assert(!partial_source(&im, &t, &seen));
    done = 9;
    // The dirty CPU rows can be entirely outside [100,104).
    assert(partial_source(&im, &t, &seen) && seen == 6);
    hole = 1;
    assert(!partial_source(&im, &t, &seen));
    hole = 0;
    im.vpool = 1;
    assert(!partial_source(&im, &t, &seen));
}
""")

    def test_completed_writes(self):
        src = (VK / "vka_tex.c").read_text()
        self.run_c("""
typedef struct { void *mem; struct { uint64_t size; } L; int eligible; } vka_img;
""" + function(src, "typedef struct { vka_img *im; uint64_t reach; }") +
                   function(src, "static void gw_sort_images(") +
                   function(src, "static int gw_image_limit(") + """
int main(void) {
    enum { N = 1024 };
    vka_img images[N];
    gw_image by[N];
    assert(!gw_image_limit(NULL, 0, 3));
    for (int j = 0; j < N; j++) {
        images[j] = (vka_img){(void *)(uintptr_t)(64 + 64 * (rand() % 800)), {1 + rand() % 100}, 1};
        by[j] = (gw_image){images+j, 0};
    }
    images[0].mem = (void *)64;
    images[0].L.size = 8192;
    gw_sort_images(by, N);
    for (int i = 0; i < 10000; i++) {
        uint64_t lo = rand() % 52000, hi = lo + 1 + rand() % 256;
        images[i % N].eligible ^= 1;
        int limit = gw_image_limit(by, N, hi);
        int start = limit;
        while (start && by[start-1].reach > lo) start--;
        for (int j = 0; j < N; j++) {
            vka_img *im = by[j].im;
            uintptr_t a = (uintptr_t)im->mem;
            assert((j < limit) == (a < hi));
            if (im->eligible && a < hi && a + im->L.size > lo) assert(j >= start && j < limit);
        }
    }
}
""")

    def test_pending_offsets_stable_during_completed_uploads(self):
        src = (VK / "vka_tex.c").read_text()
        start = src.index("        static gw_image *by;")
        scan = src[start:src.index("                tex_t t =", start)]
        cleanup = src[src.index("        #undef GW_TAKES", start):src.index("    gw_pending_rebuild();", start)]
        self.run_c("""
#include "vka_gw_index.h"
typedef struct {
    void *mem;
    struct { uint64_t size; } L;
    int from_mem, gpu_owned, vpool;
    uint64_t gw_seen;
} vka_img;
""" + function(src, "typedef struct { vka_img *im; uint64_t reach; }") +
                   function(src, "static void gw_sort_images(") +
                   function(src, "static int gw_image_limit(") + """
static int g_nlive = 1, g_ngw = 128;
static uint64_t g_live_gen;
static gw_t g_gw[128];
static gw_index g_gwix = {.spans = {.shift = 12, .max_cells = 64}};
static vka_img image = {.mem=(void *)4096,.L={4},.from_mem=1}, *g_live[] = {&image};
#define vka_done() 1
#define VKA_ENV(name, def) 1
#define img_pool_dead(im) 0
int main(void) {
    for (int i = 0; i < g_ngw; i++) {
        uint64_t lo = (i == 127 ? 1 : i) * 4096;
        g_gw[i] = (gw_t){.lo=lo,.hi=lo+4,.fence=i == 0 || i == 127 ? 1 : 2,.seq=i+1,.kind=GW_FILL};
    }
    for (int i = 0; i < 20; i++) gw_first(&g_gwix, g_gw, g_ngw, 4096, 4100);
    int visits = 0;
    {
""" + scan + """
                uint64_t seen;
                assert(!gw_direct(&g_gwix, g_gw, g_ngw, 4096, 4100, done, 0, &seen));
                visits++;
            }
        }
""" + cleanup + """
    assert(visits == 1 && g_ngw == 126 && !g_gwix.indexed);
    for (int i = 0; i < g_ngw; i++) assert(g_gw[i].seq == i+2);
}
""")

    def test_completed_writes_without_index_memory(self):
        src = (VK / "vka_tex.c").read_text()
        start = src.index("        static gw_image *by;")
        scan = src[start:src.index("                tex_t t =", start)]
        self.run_c("""
typedef struct {
    void *mem;
    struct { uint64_t size; } L;
    int from_mem, gpu_owned, vpool, hits;
    uint64_t gw_seen;
} vka_img;
typedef struct { uint64_t fence, lo, hi, seq; } gw_t;
""" + function(src, "typedef struct { vka_img *im; uint64_t reach; }") +
                   function(src, "static void gw_sort_images(") +
                   function(src, "static int gw_image_limit(") + """
static int fail, keep_setting, g_nlive, g_ngw = 1;
static uint64_t g_live_gen;
static gw_t g_gw[] = {{1, 100, 110, 2}};
static vka_img images[300], *g_live[300];
#define vka_done() 1
#define VKA_ENV(name, def) keep_setting
#define img_pool_dead(im) 0
#define realloc(p,n) (fail ? NULL : realloc(p,n))
static void scan(void) {
""" + scan + """
                im->hits++;
            }
        }
}
int main(void) {
    for (int i = 0; i < 300; i++) {
        images[i] = (vka_img){.mem=(void *)(uintptr_t)(i+1),.L={10},.from_mem=1};
        g_live[i] = &images[i];
    }
    images[99].gw_seen = 2;
    images[100].gpu_owned = 1;
    images[101].vpool = 1;
    images[102].from_mem = 0;
    for (int round = 0; round < 6; round++) {
        // Fail initial allocation, succeed, fail growth in both modes, recover and reuse.
        fail = round == 0 || round == 2 || round == 3;
        keep_setting = round != 3;
        g_nlive = round < 2 ? 110 : 300;
        if (round == 0 || round == 2) g_live_gen++;
        scan();
        for (int i = 0; i < 300; i++) {
            int hit = i >= 90 && i < 109 && (i < 99 || i > 102);
            assert(images[i].hits == hit * (round+1));
        }
    }
}
""")

    def test_encoder_payload(self):
        src = (VK / "vka_enc.c").read_text()
        pieces = [line for line in src.splitlines() if line.startswith(
            ("#define A8(", "static inline uint8_t *cpy(", "static int is_img(", "static int is_texel("))
            or line.endswith(("} r_vb;", "} r_push;"))]
        self.run_c("""
#include <vulkan/vulkan_core.h>
#define CB_FIELD
#define DIRECT(...)
#define FALLBACK(...) abort()
static _Alignas(16) uint8_t record[4096];
#define BEGIN(type, op, size) type *r = (void *)record; uint8_t *at = record + sizeof *r, *end = at + (size)
#define END() assert(at == end && end <= record + sizeof record)
""" + "\n".join(pieces) + "\n" + function(src, "static void VKAPI_CALL e_vkCmdBindVertexBuffers2") +
                   function(src, "static inline void *copy_descriptors(") +
                   function(src, "static void VKAPI_CALL e_vkCmdPushDescriptorSetKHR") + """
int main(void) {
    VkBuffer b[2] = {0};
    VkDeviceSize a[] = {7, 9};
    for (unsigned mask = 0; mask < 4; mask++) {
        e_vkCmdBindVertexBuffers2(NULL, 0, 2, b, a, mask & 1 ? a : NULL, mask & 2 ? a : NULL);
        r_vb *v = (void *)record;
        assert(v->o != a && v->o[1] == 9);
        assert(mask & 1 ? v->sz && v->sz[0] == 7 : !v->sz);
        assert(mask & 2 ? v->st && v->st[1] == 9 : !v->st);
    }
    VkDescriptorImageInfo im[2] = {0};
    VkDescriptorBufferInfo buf[2] = {0};
    VkBufferView view[2] = {0};
    for (int n = 1; n <= 2; n++) {
        im[n-1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        buf[n-1].range = 42;
        view[n-1] = (VkBufferView)(uintptr_t)12;
        VkWriteDescriptorSet w[] = {
            {.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,.descriptorCount=n,.pImageInfo=im},
            {.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,.descriptorCount=n,.pBufferInfo=buf},
            {.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,.descriptorCount=n,.pTexelBufferView=view}};
        e_vkCmdPushDescriptorSetKHR(NULL, 0, NULL, 0, 3, w);
        const VkWriteDescriptorSet *out = ((r_push *)record)->w;
        assert(out != w && out[0].pImageInfo != im && out[1].pBufferInfo != buf && out[2].pTexelBufferView != view);
        assert(out[0].pImageInfo[n-1].imageLayout == VK_IMAGE_LAYOUT_GENERAL);
        assert(out[1].pBufferInfo[n-1].range == 42 && out[2].pTexelBufferView[n-1] == view[n-1]);
    }
}
""")

    def test_lz4b_windows(self):
        self.run_c("""
typedef struct { uint64_t off, stored, size; } nup_z;
typedef struct { nup_z *z; } nup_aux;
typedef struct { int fd; nup_aux *aux; } romfs_img;
enum { B = 4096, N = 129, SIZE = (N-1)*B + 17, TABLE = 16 + 8*(N+1) };
static uint8_t file[TABLE + SIZE], raw[SIZE], out[SIZE];
static int calls;
static int romfs_image_read(int fd, void *p, size_t n, off_t off) {
    assert(off >= 0 && off+n <= sizeof file);
    calls++;
    memcpy(p, file+off, n);
    return 1;
}
""" + function((DM / "host/nx_nca.h").read_text(), "static int nx_lz4(") +
                   function((DM / "host/nup_image.h").read_text(), "static int nup_lz4b_read(") + """
int main(void) {
    memcpy(file, "LZ4B", 4);
    file[4] = 12; file[8] = N;
    uint64_t pos = TABLE;
    for (int i = 0; i < N; i++) {
        memcpy(file+16+8*i, &pos, 8);
        size_t len = i == N-1 ? 17 : B;
        memset(raw+B*i, i+1, len);
        if (i == 64) {
            file[pos++] = 0x1f; file[pos++] = i+1; file[pos++] = 1; file[pos++] = 0;
            int extra = B - 1 - 19 - 5;
            while (extra >= 255) { file[pos++] = 255; extra -= 255; }
            file[pos++] = extra; file[pos++] = 0x50;
            memset(file+pos, i+1, 5); pos += 5;
        } else { memcpy(file+pos, raw+B*i, len); pos += len; }
    }
    memcpy(file+TABLE-8, &pos, 8);
    nup_z z = {0, pos, SIZE};
    nup_aux aux = {&z}; romfs_img m = {0, &aux};
    for (int i = 0; i < N; i++) {
        size_t start = i*B+5, len = SIZE-start-2;
        calls = 0;
        assert(nup_lz4b_read(&m, 0, start, out, len));
        assert(!memcmp(out, raw+start, len));
        assert(calls == 3 + N-i + (N-i+63)/64);
    }
    assert(nup_lz4b_read(&m, 0, 64*B+12, out, 1) && *out == 65);
    assert(!nup_lz4b_read(&m, 0, SIZE, out, 1));
    memset(file+16+65*8, 0, 8);
    assert(!nup_lz4b_read(&m, 0, 0, out, SIZE));
}
""")
