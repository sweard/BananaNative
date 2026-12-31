// Previous set 0 of one bind point. One entry per write from vka_draw.c.
// Callers invalidate by clearing n on a new command buffer or a competing bind.
#pragma once
#include <stdint.h>
#include <string.h>

enum { VKAP_MAX = 512 };
enum { VKAP_BASELINE, VKAP_COMPUTE, VKAP_COMBINED };
typedef struct { uint64_t binding, a, b, c; } vkap_key;
typedef struct { VkPipelineLayout layout; uint32_t n; vkap_key *w; } vkap_state;

static inline int vkap_valid(const VkWriteDescriptorSet *w) {
    return w->descriptorCount == 1 && (w->dstBinding | w->dstArrayElement) <= UINT16_MAX;
}

static inline vkap_key vkap_descriptor(const VkWriteDescriptorSet *w) {
    vkap_key k = {.binding = (uint64_t)w->dstBinding | (uint64_t)w->dstArrayElement << 16 | (uint64_t)w->descriptorType << 32};
    if (w->pBufferInfo) { k.a = (uint64_t)w->pBufferInfo->buffer; k.b = w->pBufferInfo->offset; k.c = w->pBufferInfo->range; }
    else if (w->pImageInfo) { k.a = (uint64_t)w->pImageInfo->sampler; k.b = (uint64_t)w->pImageInfo->imageView; k.c = w->pImageInfo->imageLayout; }
    else if (w->pTexelBufferView) k.a = (uint64_t)*w->pTexelBufferView;
    else k.a = k.b = k.c = 1;
    return k;
}

// Diagnostic reference for the two variants without in-place comparison.
// Materialize all keys, check equality, scan for changes, then swap. Reuse
// the regular snapshot format so both paths share every invalidation site.
static inline int vkap_snapshot(vkap_state *prev, VkPipelineLayout layout, const VkWriteDescriptorSet *writes,
                                uint32_t n, int dedup, int delta, VkWriteDescriptorSet *changed) {
    // The single replay worker rotates one spare buffer between both bind points.
    static vkap_key spare[VKAP_MAX], *next = spare;
    for (uint32_t i = 0; i < n; i++) {
        if (!vkap_valid(&writes[i])) { prev->n = 0; return -1; }
        next[i] = vkap_descriptor(&writes[i]);
    }
    size_t bytes = n * sizeof *next;
    int same = prev->n == n && prev->layout == layout;
    if (dedup && same && !memcmp(prev->w, next, bytes)) return 0;
    int count = 0;
    if (delta && same) for (uint32_t i = 0; i < n; i++) {
        if (prev->w[i].binding != next[i].binding) { count = 0; break; }
        if (memcmp(&prev->w[i], &next[i], sizeof *next)) changed[count++] = writes[i];
    }
    vkap_key *old = prev->w;
    prev->w = next; next = old;
    prev->layout = layout;
    prev->n = n;
    return count ? count : -1;
}

// Return -1 for a full push, 0 to keep the existing descriptors, or the
// number of changed writes. A mismatch late in the list rules out a partial
// push. Finish replacing the snapshot without comparing the remaining writes.
static inline int vkap_diff(vkap_state *prev, VkPipelineLayout layout, const VkWriteDescriptorSet *writes,
                            uint32_t n, int dedup, int delta, VkWriteDescriptorSet *changed) {
    int same = prev->n == n && prev->layout == layout;
    delta = delta && same;
    uint32_t i = 0;
    int count = 0;
    for (; i < n && (same || delta); i++) {
        const VkWriteDescriptorSet *w = &writes[i];
        if (!vkap_valid(w)) { prev->n = 0; return -1; }
        vkap_key k = vkap_descriptor(w);
        vkap_key *old = &prev->w[i];
        if (!memcmp(old, &k, sizeof k)) continue;
        same = 0;
        if (old->binding != k.binding) delta = 0;
        if (delta) changed[count++] = *w;
        *old = k;
    }
    for (; i < n; i++) {
        if (!vkap_valid(&writes[i])) { prev->n = 0; return -1; }
        prev->w[i] = vkap_descriptor(&writes[i]);
    }
    prev->layout = layout;
    prev->n = n;
    if (same && dedup) return 0;
    return delta && count ? count : -1;
}
