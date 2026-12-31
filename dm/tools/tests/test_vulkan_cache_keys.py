"""Check the replay's cache keys and the largest supported push without a Vulkan driver."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

DM = Path(__file__).resolve().parents[2]


class VulkanCacheKeys(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cc"), "C compiler required")
    def test_push_and_state(self):
        draw = (DM / "gfx/vk_android/vka_draw.c").read_text()
        tex = (DM / "gfx/vk_android/vka_tex.c").read_text()

        def function(src, name):
            start = src.index("static int " + name + "(")
            return src[start:src.index("\n}", start) + 2] + "\n"

        code = """
#include <assert.h>
#include <vulkan/vulkan_core.h>
#include "nvn_obj.h"
#include "vka_push.h"
static int delta_on = 1, dedup_on = 1;
#define VKA_ENV(key, fallback) (!strcmp(key, "DM_VK_PUSH_DELTA") ? delta_on : dedup_on)
static int g_replay_variant;
"""
        code += draw[draw.index("typedef struct { VkWriteDescriptorSet w["):draw.index("static writes_t g_w;") + len("static writes_t g_w;")] + "\n"
        code += draw[draw.index("static vkap_key g_push_keys["):draw.index("// The replay statistics' line: driver segments")]
        code += draw[draw.index("static VkWriteDescriptorSet g_dw["):draw.index("static int push_same(")]
        code += function(draw, "push_same") + function(draw, "rt_equal") + function(tex, "sampler_equal")
        code += """
static void check_push(int variant) {
    g_replay_variant = variant;
    g_pd[0].n = g_pd[1].n = 0;
    memset(&g_w, 0, sizeof g_w);
    VkPipelineBindPoint bp = VK_PIPELINE_BIND_POINT_GRAPHICS;
    VkPipelineLayout layout = (VkPipelineLayout)(uintptr_t)1;
    g_w.n = sizeof g_w.w / sizeof g_w.w[0];
    for (unsigned i = 0; i < g_w.n; ++i) {
        g_w.w[i].dstBinding = i;
        g_w.w[i].descriptorCount = 1;
        g_w.w[i].pBufferInfo = &g_w.bi[i];
    }
    assert(push_same(bp, layout) == 0);
    assert(push_same(bp, layout) == 1);
    g_w.bi[g_w.n - 1].offset = 64;
    assert(push_same(bp, layout) == 2 && g_dwn == 1 && g_dw[0].dstBinding == g_w.n - 1);
    assert(push_same(VK_PIPELINE_BIND_POINT_COMPUTE, layout) == 0);
    assert(push_same(bp, layout) == 1);
    // A changed binding at the end invalidates an earlier partial update.
    g_w.bi[0].range = 256;
    g_w.w[g_w.n - 1].dstArrayElement = 1;
    assert(push_same(bp, layout) == 0 && !g_dwn);
    assert(push_same(bp, layout) == 1);
    g_w.w[1].descriptorCount = 2;
    assert(push_same(bp, layout) == 0 && !g_pd[0].n);
    g_w.w[1].descriptorCount = 1;
    assert(push_same(bp, layout) == 0);
    layout = (VkPipelineLayout)(uintptr_t)2;
    assert(push_same(bp, layout) == 0);
    g_w.w[0].pBufferInfo = NULL;
    g_w.w[0].pImageInfo = &g_w.ii[0];
    g_w.w[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    assert(push_same(bp, layout) == 0);
    g_w.ii[0].imageView = (VkImageView)(uintptr_t)9;
    assert(push_same(bp, layout) == 2 && g_dwn == 1);
    delta_on = 0;
    g_w.ii[0].imageView = (VkImageView)(uintptr_t)10;
    assert(push_same(bp, layout) == 0 && !g_dwn);
    assert(push_same(bp, layout) == 1);
    dedup_on = 0;
    assert(push_same(bp, layout) == 0);
    delta_on = dedup_on = 1;
    g_w.w[0].dstBinding = 65536;
    assert(push_same(bp, layout) == 0 && !g_pd[0].n);
}
int main(void) {
    check_push(VKAP_BASELINE);
    check_push(VKAP_COMBINED);
    p_set_rt a = {.n = 1}, b = a;
    b.cview[0].format = 1;
    assert(rt_equal(&a, &b));
    a.has_cview[0] = b.has_cview[0] = 1;
    assert(!rt_equal(&a, &b));
    samp_par x = {0}, y = x;
    assert(sampler_equal(&x, &y));
    y.border[3] = -0.0f;
    assert(!sampler_equal(&x, &y));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "cache_keys"
            subprocess.run(["cc", "-std=gnu11", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                            "-I", DM / "third_party/vulkan-headers/include", "-I", DM / "gfx/nvn",
                            "-I", DM / "gfx/nvn/include", "-I", DM / "gfx/vk_android", "-x", "c", "-", "-o", exe],
                           input=code, text=True, check=True, timeout=60)
            subprocess.run([exe], check=True, timeout=30)
