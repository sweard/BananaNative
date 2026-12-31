// The fields used by vka_push.h, so the host test needs no Vulkan SDK.
#include <assert.h>
#include <stdint.h>
typedef uint64_t VkPipelineLayout, VkBufferView;
typedef struct { uint64_t buffer, offset, range; } VkDescriptorBufferInfo;
typedef struct { uint64_t sampler, imageView; uint32_t imageLayout; } VkDescriptorImageInfo;
typedef struct {
    uint32_t dstBinding, dstArrayElement, descriptorType, descriptorCount;
    const VkDescriptorBufferInfo *pBufferInfo;
    const VkDescriptorImageInfo *pImageInfo;
    const VkBufferView *pTexelBufferView;
} VkWriteDescriptorSet;
#include "../vk_android/vka_push.h"

static void check(int (*diff)(vkap_state *, VkPipelineLayout, const VkWriteDescriptorSet *,
                              uint32_t, int, int, VkWriteDescriptorSet *)) {
    static vkap_key keys[2][VKAP_MAX];
    vkap_state gfx = {.w = keys[0]}, cs = {.w = keys[1]};
    VkDescriptorBufferInfo buf = {1, 2, 3};
    VkDescriptorImageInfo image = {4, 5, 6};
    VkBufferView view = 7;
    VkWriteDescriptorSet w[] = {
        {.descriptorCount = 1, .descriptorType = 6, .pBufferInfo = &buf},
        {.descriptorCount = 1, .descriptorType = 1, .dstBinding = 1, .pImageInfo = &image},
        {.descriptorCount = 1, .descriptorType = 4, .dstBinding = 2, .pTexelBufferView = &view}
    }, changed[3];
    assert(diff(&gfx, 1, w, 3, 1, 1, changed) == -1);
    assert(diff(&cs, 1, w, 3, 1, 1, changed) == -1);
    assert(diff(&gfx, 1, w, 3, 1, 1, changed) == 0);
    buf.offset++;
    view++;
    assert(diff(&gfx, 1, w, 3, 1, 1, changed) == 2);
    assert(changed[0].pBufferInfo == &buf && changed[1].pTexelBufferView == &view);
    image.sampler++;
    assert(diff(&gfx, 1, w, 3, 1, 1, changed) == 1 && changed[0].pImageInfo == &image);
    assert(diff(&cs, 1, w, 3, 1, 1, changed) == 3);

    // An early difference followed by a late binding mismatch replaces the entire snapshot.
    buf.range++;
    w[2].dstArrayElement++;
    assert(diff(&gfx, 1, w, 3, 1, 1, changed) == -1);
    assert(diff(&gfx, 1, w, 3, 1, 1, changed) == 0);
    assert(diff(&gfx, 1, w, 3, 0, 1, changed) == -1);
    image.imageLayout++;
    assert(diff(&gfx, 1, w, 3, 1, 0, changed) == -1);
    assert(diff(&gfx, 1, w, 3, 1, 0, changed) == 0);
    assert(diff(&gfx, 2, w, 3, 1, 1, changed) == -1);
    assert(diff(&gfx, 2, w, 2, 1, 1, changed) == -1);
    w[1].descriptorCount = 2;
    assert(diff(&gfx, 2, w, 2, 1, 1, changed) == -1 && gfx.n == 0);
    w[1].descriptorCount = 1;
    assert(diff(&gfx, 2, w, 2, 1, 1, changed) == -1);
    gfx.n = 0;
    assert(diff(&gfx, 2, w, 2, 1, 1, changed) == -1);
}
int main(void) {
    check(vkap_snapshot);
    check(vkap_diff);
    return 0;
}
