#if defined(__ANDROID__)
#include "vka.h"
#include "vka_vela.h"
#include <dlfcn.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <limits.h>

static vka_vela_api api;
static pthread_once_t once = PTHREAD_ONCE_INIT;

static void load_vela(void) {
    const char *root = getenv("DM_VELA_ROOT");
    if (!root) return;
    void *lib = dlopen("libbanana_vela.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) { VRED("Vela bridge: %s", dlerror()); return; }
    __typeof__(vela_init) *init = dlsym(lib, "vela_init");
    vka_vela_api found = {dlsym(lib, "vela_upscale"), dlsym(lib, "vela_interpolate"), dlsym(lib, "vela_interpolate_format"), dlsym(lib, "vela_interpolate_rife"), dlsym(lib, "vela_interpolate_model"),
                          dlsym(lib, "vela_interpolate_dispatch")};
    if (!init || !found.upscale || !found.interpolate ||
        !init(V.inst, V.pd, V.dev, V.qf, vk.vkGetInstanceProcAddr, vk.vkGetDeviceProcAddr, root)) {
        VRED("Vela HTP backend unavailable"); return;
    }
    char path[PATH_MAX]; struct stat st;
    int n = snprintf(path, sizeof path, "%s/fg/mlfi", root);
    found.mlfi_fg40 = n > 0 && n < (int)sizeof path && !stat(path, &st) && S_ISDIR(st.st_mode);
    api = found;
}
const vka_vela_api *vka_vela_get(void) {
    pthread_once(&once, load_vela);
    return api.upscale ? &api : NULL;
}
#endif
