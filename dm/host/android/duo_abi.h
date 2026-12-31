// ARM64 wire layout for the public Eden Duo module v1 interface.
// https://github.com/igawa6/eden-duo-companions/blob/main/docs/MODULE_GUIDE.md
#pragma once
#include <stddef.h>
#include <stdint.h>

#define DUO_ABI UINT64_C(0x8d3f5b1e6a70c429)
#define DUO_EXT UINT64_C(0x719d8b206e4fa351)
#define DUO_WRITE UINT64_C(0x5e3b9d17a2c4f680)
enum { DUO_HEAP_WRITE = 1, DUO_ROM = 4, DUO_IMAGES = 16 };
typedef uint32_t duo_bool;
typedef struct {
    uint32_t version, size, reserved;
    uint64_t hash, capabilities;
    void *ctx;
    uint64_t title;
    uint8_t build[32];
    uint64_t base, span;
    uint64_t (*tick)(void *), (*start)(void *), (*end)(void *);
    duo_bool (*mapped)(void *, uint64_t, size_t);
    duo_bool (*read)(void *, uint64_t, void *, size_t);
    const uint8_t *(*pointer)(void *, uint64_t, size_t);
    duo_bool (*write)(void *, uint64_t, const void *, size_t);
    void (*log)(void *, uint32_t, const char *);
    void (*begin)(void *);
    void (*integer)(void *, const char *, int64_t);
    void (*number)(void *, const char *, double);
    void (*string)(void *, const char *, const char *);
    void (*address)(void *, const char *, uint64_t);
    void (*map)(void *, const void *);
    void (*finish)(void *);
    void *call, *poll;
    size_t (*rom)(void *, const char *, uint64_t, void *, size_t);
    int64_t (*get_int)(void *, const char *, int64_t);
    double (*get_num)(void *, const char *, double);
    const char *(*get_str)(void *, const char *);
} duo_host;
typedef struct {
    uint32_t version, size, reserved;
    uint64_t hash, title;
    const char *name;
    uint64_t required;
    duo_bool (*accept)(const char *);
    void *(*create)(const duo_host *, const char *);
    void (*destroy)(void *);
    void (*sample)(void *, const duo_host *);
    void (*tick)(void *, const duo_host *);
} duo_module;
typedef struct { uint32_t version, size; uint64_t hash; } duo_header;
typedef struct {
    duo_header header;
    void *ctx;
    uint64_t mailbox, length;
    void *load32, *load64, *store32, *store64, *astc;
} duo_services;
typedef void (*duo_pixels)(void *, uint32_t, uint32_t, const uint8_t *, size_t);
typedef struct {
    duo_header header;
    void (*configure)(void *, const duo_services *);
    duo_bool (*action)(void *, const char *, int64_t);
    duo_bool (*image)(void *, const duo_host *, const char *, void *, duo_pixels);
} duo_extensions;
typedef struct {
    uint64_t address;
    uint32_t size, reserved;
    const void *expect, *value;
} duo_op;
typedef struct {
    duo_header header;
    void *ctx;
    duo_bool (*batch)(void *, const duo_op *, uint32_t);
} duo_writes;
typedef struct {
    duo_header header;
    void (*configure)(void *, const duo_writes *);
} duo_writer;

static inline int duo_accept(const duo_module *m, const duo_host *h, const char *build) {
    return m && m->version == 1 && m->size == sizeof *m && m->hash == DUO_ABI &&
        m->title == h->title && !(m->required & ~h->capabilities) &&
        m->create && m->destroy && m->sample && m->accept && m->accept(build);
}
_Static_assert(sizeof(duo_module) == 88 && sizeof(duo_host) == 264, "DSMod ABI");
