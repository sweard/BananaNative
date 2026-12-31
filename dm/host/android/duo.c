// One game per process. All module entry points run serially on the companion worker.
#include "../hle.h"
#include "duo_abi.h"
#include "duo_panes.h"
#include "duo_values.h"
#include <jni.h>
#include <dlfcn.h>
#include <ctype.h>

extern size_t dm_duo_rom(const char *, uint64_t, void *, size_t);
extern void dm_duo_button(uint64_t);
extern int dm_duo_exchange(uint64_t, uint8_t, uint8_t);
extern int dm_guest_alias_read(uint64_t, void *, size_t);
extern int dm_guest_heap_readable(uint64_t, size_t);

#define JNI(name) Java_dev_nxnative_android_DuoRuntime_##name
static module_t *main_image;
static void *library, *instance;
static const duo_module *module;
static const duo_extensions *ext;
static duo_host host;
static uint64_t ticks;
static JNIEnv *env;
static jobject receiver;
static jmethodID publish;

static uint64_t tick(void *ctx) { return ticks; }
static uint64_t start(void *ctx) { uint64_t b; dm_guest_heap_range(&b, NULL); return b; }
static uint64_t end(void *ctx) { uint64_t b; size_t n; dm_guest_heap_range(&b, &n); return b + n; }
static int in_main(uint64_t addr, size_t n) {
    return n && n <= host.span && addr >= host.base && addr - host.base <= host.span - n;
}
static duo_bool mapped(void *ctx, uint64_t addr, size_t n) {
    return in_main(addr, n) || dm_guest_heap_readable(addr, n) || !dm_guest_alias_read(addr, NULL, n);
}
static duo_bool read_guest(void *ctx, uint64_t addr, void *out, size_t n) {
    if (!out || !n) return 0;
    if (!in_main(addr, n)) return !dm_guest_heap_read(addr, out, n) || !dm_guest_alias_read(addr, out, n);
    memcpy(out, (const void *)addr, n);
    return 1;
}
// The interface promises memory within one 4 KiB page, or NULL. The game can shrink its heap at any time, so heap and
// alias pages are copies. A module may hold several during one call.
static const uint8_t *pointer(void *ctx, uint64_t addr, size_t n) {
    static _Alignas(4096) uint8_t pages[32][4096];
    static unsigned next;
    size_t at = addr & 4095;
    if (!n || n > 4096 - at) return NULL;
    if (in_main(addr, n)) return (const uint8_t *)addr;
    uint8_t *copy = pages[next++ % 32] + at;
    return read_guest(ctx, addr, copy, n) ? copy : NULL;
}
static duo_bool write_guest(void *ctx, uint64_t addr, const void *data, size_t n) {
    return data && n && n <= 64 && !dm_guest_heap_write(addr, data, n);
}
static duo_bool batch(void *ctx, const duo_op *op, uint32_t count) {
    return count == 1 && op && !op->reserved && op->size == 1 && op->expect && op->value &&
        dm_duo_exchange(op->address, *(const uint8_t *)op->expect, *(const uint8_t *)op->value);
}
static size_t rom(void *ctx, const char *path, uint64_t off, void *buf, size_t n) {
    return path ? dm_duo_rom(path, off, buf, n) : 0;
}
static void note(void *ctx, uint32_t level, const char *s) { LOG("companion: %s", s); }
static void noop(void *ctx) {}
static void no_map(void *ctx, const void *frame) {}   // map output is not among the capabilities

static duo_value values[DUO_VALUES];
static int waiting;   // a value was published while no panel could take it
static duo_panes panes = { .lock = PTHREAD_MUTEX_INITIALIZER };
void dm_duo_pane(uint64_t pane) { duo_panes_offer(&panes, pane); }

static int64_t get_int(void *ctx, const char *key, int64_t fallback) {
    if (!strcmp(key, "__ui2d_next")) return (int64_t)duo_panes_next(&panes);
    if (!strcmp(key, "__aux_present")) return 1;
    duo_value *v = duo_value_find(values, key, 0);
    return v ? v->integer : fallback;
}
static double get_num(void *ctx, const char *key, double fallback) {
    duo_value *v = duo_value_find(values, key, 0);
    return v ? v->number : fallback;
}
static const char *get_str(void *ctx, const char *key) {
    duo_value *v = duo_value_find(values, key, 0);
    return v ? v->text : NULL;
}
static void deliver(duo_value *v) {
    if ((*env)->ExceptionCheck(env)) return;
    jstring k = (*env)->NewStringUTF(env, v->key);
    if (!k) return;
    jstring t = v->text ? (*env)->NewStringUTF(env, v->text) : NULL;
    if (!v->text || t) {
        (*env)->CallVoidMethod(env, receiver, publish, k, v->number, t);
        v->sent = 1;
    }
    (*env)->DeleteLocalRef(env, k);
    if (t) (*env)->DeleteLocalRef(env, t);
}
static void put(const char *key, double n, int64_t i, const char *s) {
    duo_value *v = duo_value_put(values, key, n, i, s);
    if (!v) return;
    if (receiver) deliver(v); else waiting = 1;
}
static void integer(void *ctx, const char *key, int64_t i) { put(key, i, i, NULL); }
static void number(void *ctx, const char *key, double n) { put(key, n, n >= -0x1p63 && n < 0x1p63 ? (int64_t)n : 0, NULL); }
static void address(void *ctx, const char *key, uint64_t a) { put(key, a, a, NULL); }
static void string(void *ctx, const char *key, const char *s) { put(key, 0, 0, s); }

JNIEXPORT jstring JNICALL JNI(build)(JNIEnv *e, jclass cls) {
    // The mount is published after loading and relocating main.
    if (!dm_duo_rom(NULL, 0, NULL, 0)) return NULL;
    for (int i = 0; i < g_nmod; ++i) {
        if (strcmp(g_mod[i].name, "main")) continue;
        main_image = &g_mod[i];
        return (*e)->NewStringUTF(e, main_image->build_id);
    }
    return NULL;
}
JNIEXPORT void JNICALL JNI(stop)(JNIEnv *e, jclass cls) {
    dm_duo_button(0);
    if (instance) module->destroy(instance);
    duo_panes_stop(&panes);
    if (library) dlclose(library);
    library = instance = NULL;
    module = NULL;
    ext = NULL;
    ticks = 0;
    waiting = 0;
    duo_values_clear(values);
}
JNIEXPORT jboolean JNICALL JNI(open)(JNIEnv *e, jobject self, jlong title, jstring path, jstring config) {
    if ((uint64_t)title != strtoull(DM_GAME_ID, NULL, 16)) return 0;
    if (!main_image || strlen(main_image->build_id) != 32 || library) return 0;
    host = (duo_host){ .version = 1, .size = sizeof host, .hash = DUO_ABI, .title = title,
        .base = (uintptr_t)main_image->base, .span = main_image->guest_size,
        .capabilities = DUO_ROM | DUO_IMAGES | DUO_HEAP_WRITE,
        .tick = tick, .start = start, .end = end, .mapped = mapped, .read = read_guest,
        .pointer = pointer, .map = no_map, .write = write_guest, .log = note, .begin = noop, .finish = noop,
        .integer = integer, .number = number, .string = string, .address = address,
        .rom = rom, .get_int = get_int, .get_num = get_num, .get_str = get_str };
    if (!path) return 1;
    char hex[65];
    for (int i = 0; i < 16; ++i) {
        if (sscanf(main_image->build_id + i * 2, "%2hhx", &host.build[i]) != 1) return 0;
    }
    for (int i = 0; i < 32; ++i) snprintf(hex + i * 2, 3, "%02X", host.build[i]);
    const char *name = (*e)->GetStringUTFChars(e, path, NULL);
    if (!name) return 0;
    library = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    (*e)->ReleaseStringUTFChars(e, path, name);
    if (!library) { LOG("[RED] companion: %s", dlerror()); return 0; }
    const duo_module *(*get)(uint32_t, uint64_t) = dlsym(library, "eden_dsmod_get_module");
    const duo_extensions *(*images)(uint32_t, uint64_t) = dlsym(library, "eden_dsmod_get_extensions");
    const duo_writer *(*writes)(uint32_t, uint64_t) = dlsym(library, "eden_dsmod_get_write_extensions");
    module = get ? get(1, DUO_ABI) : NULL;
    if (!duo_accept(module, &host, hex)) goto fail;
    ext = images ? images(1, DUO_EXT) : NULL;
    if ((!ext && (module->required & DUO_IMAGES)) || (ext && (ext->header.version != 1 || ext->header.size != sizeof *ext || ext->header.hash != DUO_EXT))) goto fail;
    publish = (*e)->GetMethodID(e, (*e)->GetObjectClass(e, self), "publish", "(Ljava/lang/String;DLjava/lang/String;)V");
    if (!publish) goto fail;
    const char *json = (*e)->GetStringUTFChars(e, config, NULL);
    if (!json) goto fail;
    instance = module->create(&host, json);
    (*e)->ReleaseStringUTFChars(e, config, json);
    if (!instance) goto fail;
    static const duo_services services = { .header = {1, sizeof services, DUO_EXT} };
    if (ext && ext->configure) ext->configure(instance, &services);
    if (writes) {
        const duo_writer *w = writes(1, DUO_WRITE);
        static const duo_writes api = {{1, sizeof api, DUO_WRITE}, NULL, batch};
        if (!w || w->header.version != 1 || w->header.size != sizeof *w || w->header.hash != DUO_WRITE || !w->configure) goto fail;
        w->configure(instance, &api);
    }
    LOG("companion: loaded %s for %.16s", module->name, hex);
    return 1;
fail:
    if (module && module->hash == DUO_ABI && module->required & ~host.capabilities)
        LOG("[RED] companion: module needs host capabilities %#llx, not offered here", (unsigned long long)(module->required & ~host.capabilities));
    LOG("[RED] companion: module rejected for %.16s", hex);
    JNI(stop)(e, NULL);
    return 0;
}
JNIEXPORT void JNICALL JNI(sample)(JNIEnv *e, jobject self) {
    if (!instance) return;
    env = e;
    receiver = self;
    ++ticks;
    module->sample(instance, &host);
    if (module->tick) module->tick(instance, &host);
    // What create, an action or an image published in between
    if (waiting) {
        waiting = 0;
        for (int i = 0; i < DUO_VALUES; ++i) if (values[i].key && !values[i].sent) deliver(&values[i]);
    }
    receiver = NULL;
}
JNIEXPORT jboolean JNICALL JNI(action)(JNIEnv *e, jclass cls, jstring name, jlong arg) {
    if (!instance || !ext || !ext->action) return 0;
    const char *s = (*e)->GetStringUTFChars(e, name, NULL);
    if (!s) return 0;
    int ok = ext->action(instance, s, arg);
    (*e)->ReleaseStringUTFChars(e, name, s);
    return ok;
}
JNIEXPORT void JNICALL JNI(button)(JNIEnv *e, jclass cls, jlong bits) { dm_duo_button(bits); }

static void pixels(void *dst, uint32_t w, uint32_t h, const uint8_t *rgba, size_t len) {
    if (!w || !h || w > 4096 || h > 4096 || len != w * h * 4 || !rgba) return;
    jintArray result = (*env)->NewIntArray(env, w * h + 2);
    if (!result) return;
    jint *p = (*env)->GetIntArrayElements(env, result, NULL);
    if (!p) return;
    p[0] = w; p[1] = h;
    for (unsigned i = 0; i < w * h; i++, rgba += 4)
        p[i+2] = ((uint32_t)rgba[3] << 24) | (rgba[0] << 16) | (rgba[1] << 8) | rgba[2];
    (*env)->ReleaseIntArrayElements(env, result, p, 0);
    *(jintArray *)dst = result;
}
JNIEXPORT jintArray JNICALL JNI(image)(JNIEnv *e, jclass cls, jstring key) {
    if (!instance || !ext || !ext->image) return NULL;
    env = e;
    jintArray result = NULL;
    const char *s = (*e)->GetStringUTFChars(e, key, NULL);
    if (!s) return NULL;
    ext->image(instance, &host, s, &result, pixels);
    (*e)->ReleaseStringUTFChars(e, key, s);
    return result;
}
JNIEXPORT jlong JNICALL JNI(read)(JNIEnv *e, jclass cls, jlong addr, jint bytes, jboolean relative) {
    uint64_t n = 0;
    if (relative) {
        if (addr < 0 || addr >= host.span) return 0;
        addr += host.base;
    }
    return bytes > 0 && bytes <= 8 && read_guest(NULL, addr, &n, bytes) ? n : 0;
}
JNIEXPORT jbyteArray JNICALL JNI(file)(JNIEnv *e, jclass cls, jstring key) {
    const char *s = (*e)->GetStringUTFChars(e, key, NULL);
    if (!s) return NULL;
    size_t n = rom(NULL, s, 0, NULL, 0);
    jbyteArray result = NULL;
    if (n && n <= (64u << 20)) {
        jbyte *buf = malloc(n);
        if (buf && rom(NULL, s, 0, buf, n) == n) {
            result = (*e)->NewByteArray(e, n);
            if (result) (*e)->SetByteArrayRegion(e, result, 0, n, buf);
        }
        free(buf);
    }
    (*e)->ReleaseStringUTFChars(e, key, s);
    return result;
}
