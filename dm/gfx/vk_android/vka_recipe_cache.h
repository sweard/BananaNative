// One complete vkGetPipelineCacheData result per recipe. Never slice a
// driver's opaque data. The trailing checksum is ours and is not passed to Vulkan.
#ifndef VKA_RECIPE_CACHE_H
#define VKA_RECIPE_CACHE_H
#include "vka_psogate.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

enum { VKRC_MAX = 8 << 20 };
static inline int vkrc_valid(const void *data, size_t n, uint64_t key, uint32_t vendor, uint32_t device, const uint8_t uuid[16]) {
    if (n <= 32 || n > VKRC_MAX || !vkpg_pcache_header_ok(data, n, vendor, device, uuid)) return 0;
    uint64_t tag;
    memcpy(&tag, (const char *)data + n, sizeof tag);
    return tag == (key ^ vkpg_hash64(data, n));
}

static inline void *vkrc_read(const char *path, uint64_t key, uint32_t vendor, uint32_t device, const uint8_t uuid[16], size_t *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    long len = !fseek(f, 0, SEEK_END) ? ftell(f) : -1;
    void *data = NULL;
    if (len > 40 && len <= VKRC_MAX + 8 && !fseek(f, 0, SEEK_SET)) {
        size_t n = (size_t)len - 8;
        data = malloc(n + 8);
        if (!data || fread(data, 1, n + 8, f) != n + 8 || !vkrc_valid(data, n, key, vendor, device, uuid)) {
            free(data);
            data = NULL;
        } else *out = n;
    }
    fclose(f);
    return data;
}

// buf has eight spare bytes. A worker owns tmp until the atomic rename.
static inline int vkrc_write(const char *path, const char *tmp, uint64_t key, void *buf, size_t n) {
    if (!buf || n <= 32 || n > VKRC_MAX) return 0;
    uint64_t tag = key ^ vkpg_hash64(buf, n);
    memcpy((char *)buf + n, &tag, sizeof tag);
    return vkpg_write_atomic(path, tmp, buf, n + 8, 0, NULL);
}
#endif
