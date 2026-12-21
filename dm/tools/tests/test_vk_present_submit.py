"""Exercise the production present slot with a mock Vulkan queue and fence."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


class PresentSubmission(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_failed_submission_frees_its_slot(self):
        # A failed submission leaves frame k's fence reset: the next wait for slot k must not spin on it, and the acquired image and semaphore are rebuilt
        src = (ROOT / 'dm/gfx/vk_android/vka_present.c').read_text(encoding='utf-8')
        one = src.index('static int present_one(')
        wait = src.index('    if (!g_fr[k].acq) {', one)
        wait = src[wait:src.index('    if (g_fr[k].held)', wait)]
        tail = src.index('    g_fr[k].held = im;', one)
        tail = src[tail:src.index('    if (pr == VK_ERROR_OUT_OF_DATE_KHR)', tail)]
        code = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <vulkan/vulkan_core.h>
static struct { VkFence fence; VkSemaphore acq; void *held; int submitted, stale_acq; } g_fr[1];
static struct { VkDevice dev; } V;
static int fail_create, fail_wait;
static int signalled = 1, waits, swaps = 1, lost, sems = 1, made = 1;
static int vka_hung(void) { return lost; }
static int g_recreate, fail_idle;
static VkResult wait_fences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t t) {
    (void)d; (void)n; (void)f; (void)all; (void)t; assert(++waits < 100); if (fail_wait) return VK_ERROR_OUT_OF_HOST_MEMORY; return signalled ? VK_SUCCESS : VK_TIMEOUT;
}
static void destroy_sem(VkDevice d, VkSemaphore s, const VkAllocationCallbacks *a) { (void)d; (void)a; assert(s == g_fr[0].acq); sems--; }
static VkResult create_sem(VkDevice d, const VkSemaphoreCreateInfo *ci, const VkAllocationCallbacks *a, VkSemaphore *s) {
    (void)d; (void)ci; (void)a; if (fail_create) return VK_ERROR_OUT_OF_HOST_MEMORY; sems++; *s = (VkSemaphore)(uintptr_t)++made; return VK_SUCCESS;
}
static struct { PFN_vkWaitForFences vkWaitForFences; PFN_vkDestroySemaphore vkDestroySemaphore; PFN_vkCreateSemaphore vkCreateSemaphore; } vk = {wait_fences, destroy_sem, create_sem};
#define VRED(...) ((void)0)
#define vka_ctl_shot_done(f) ((void)0)
#define vka_fgt_pr_done(k) ((void)0)
#define vka_tex_drop(im) ((void)0)
#define VRED_ONCE(...) ((void)0)
#define vka_device_lost(what) (lost = 1)
static int swap_destroy(int surface_too) {
    (void)surface_too;
    if (fail_idle) return 0;
    swaps = 0;
    if (g_fr[0].stale_acq) {
        destroy_sem(V.dev, g_fr[0].acq, NULL);
        g_fr[0].acq = VK_NULL_HANDLE;
        g_fr[0].stale_acq = 0;
    }
    return 1;
}
static int present(VkResult submit) {
    unsigned k = 0; void *im = 0;
''' + wait + r'''
    signalled = 0;   // vkResetFences
    VkResult r = submit, pr = r;
    if (!r) signalled = 1;   // the GPU finishes the submission
''' + tail + r'''
    return 1;
}
int main(void) {
    g_fr[0].acq = (VkSemaphore)(uintptr_t)1;
    assert(present(VK_SUCCESS) && swaps && sems == 1);
    fail_idle = 1;
    assert(!present(VK_ERROR_OUT_OF_DEVICE_MEMORY));
    assert(g_recreate && swaps && sems && g_fr[0].stale_acq);
    fail_idle = 0;
    assert(swap_destroy(0));
    assert(!swaps && !sems && !g_fr[0].acq && waits == 1);
    waits = 0; swaps = 1; fail_create = 1;
    assert(!present(VK_SUCCESS) && !g_fr[0].acq && !waits);
    fail_create = 0;
    assert(present(VK_SUCCESS) && !waits);   // the unsignalled fence is not waited for (before the fix: wait_fences' assert, the endless wait)
    assert(sems == 1 && g_fr[0].acq == (VkSemaphore)(uintptr_t)2);   // the failed present gave its image back and replaced the semaphore
    fail_wait = 1;
    assert(!present(VK_SUCCESS) && g_fr[0].submitted && waits == 1);
    fail_wait = 0;
    assert(!present(VK_ERROR_DEVICE_LOST) && lost && swaps);       // a lost device keeps the swapchain: nothing more is presented
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as td:
            exe = Path(td) / 'present'
            compiled = subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', '-I', str(ROOT / 'dm/third_party/vulkan-headers/include'),
                                       '-x', 'c', '-', '-o', str(exe)], input=code, capture_output=True, text=True)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
            self.assertEqual(ran.returncode, 0, ran.stderr)
