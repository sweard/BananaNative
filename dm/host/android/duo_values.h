// What a module published. A value stays until the module changes it: companions rely on that, although Eden Duo
// clears its snapshot on every tick. Each change reaches the panel once.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { DUO_VALUES = 4096 };
typedef struct { char *key, *text; double number; int64_t integer; int sent; } duo_value;

static inline duo_value *duo_value_find(duo_value *table, const char *key, int create) {
    uint32_t h = 0;
    for (const char *p = key; *p; ++p) h = h * 31 + (uint8_t)*p;
    for (int i = 0; i < DUO_VALUES; ++i) {
        duo_value *v = &table[(h + i) & (DUO_VALUES - 1)];
        if (!v->key) {
            if (!create || !(v->key = strdup(key))) return NULL;
            return v;
        }
        if (!strcmp(v->key, key)) return v;
    }
    return NULL;
}

// Copies the text: never keep pointers into module storage. Returns the value while the panel does not have it yet.
static inline duo_value *duo_value_put(duo_value *table, const char *key, double number, int64_t integer, const char *text) {
    duo_value *v = duo_value_find(table, key, 1);
    if (!v) return NULL;
    int same = text ? v->text && !strcmp(v->text, text) : !v->text && v->number == number && v->integer == integer;
    if (same) return v->sent ? NULL : v;
    char *copy = text ? strdup(text) : NULL;
    free(v->text);
    v->text = copy;
    v->number = number;
    v->integer = integer;
    v->sent = 0;
    return v;
}

static inline void duo_values_clear(duo_value *table) {
    for (int i = 0; i < DUO_VALUES; ++i) {
        free(table[i].key);
        free(table[i].text);
    }
    memset(table, 0, DUO_VALUES * sizeof *table);
}
