#include "../android/duo_abi.h"
#include <assert.h>
#include <string.h>

static duo_bool accept(const char *id) { return !strcmp(id, "supported"); }
static void *create(const duo_host *api, const char *config) { return NULL; }
static void destroy(void *p) {}
static void sample(void *p, const duo_host *api) {}

int main(void) {
    duo_host h = {.title = 47, .capabilities = DUO_ROM | DUO_IMAGES};
    duo_module m = {.version = 1, .size = sizeof m, .hash = DUO_ABI, .title = 47,
                    .required = DUO_ROM, .accept = accept, .create = create,
                    .destroy = destroy, .sample = sample};
    assert(duo_accept(&m, &h, "supported"));
    assert(!duo_accept(&m, &h, "wrong"));
    assert(!duo_accept(NULL, &h, "supported"));
    m.required |= DUO_HEAP_WRITE;
    assert(!duo_accept(&m, &h, "supported"));
    h.capabilities |= DUO_HEAP_WRITE;
    assert(duo_accept(&m, &h, "supported"));
    m.title++;
    assert(!duo_accept(&m, &h, "supported"));
    m.title--;
    m.hash++;
    assert(!duo_accept(&m, &h, "supported"));
    m.hash--;
    m.size--;
    assert(!duo_accept(&m, &h, "supported"));
    m.size++;
    m.destroy = NULL;
    assert(!duo_accept(&m, &h, "supported"));
    return 0;
}
