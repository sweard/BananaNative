#include "../android/duo_values.h"
#include <assert.h>
#include <stdio.h>

static duo_value table[DUO_VALUES];
static duo_value *text(const char *key, const char *s) { return duo_value_put(table, key, 0, 0, s); }
static duo_value *number(const char *key, double n) { return duo_value_put(table, key, n, (int64_t)n, NULL); }

int main(void) {
    // Published before there is a panel: the same text again still has to reach it
    duo_value *v = text("title", "Hello");
    assert(v && text("title", "Hello") == v);
    v->sent = 1;
    assert(!text("title", "Hello"));
    assert(text("title", "Bye") == v && !v->sent && !strcmp(v->text, "Bye"));
    // The first zero is news, an unchanged number is not
    v = number("lap", 0);
    assert(v);
    v->sent = 1;
    assert(!number("lap", 0));
    assert(number("lap", 2) == v && v->integer == 2);
    v->sent = 1;
    // A value can change its kind
    assert(text("lap", "2") == v);
    v->sent = 1;
    assert(number("lap", 2) == v && !v->text);
    // Values stay while the module is silent
    assert(duo_value_find(table, "title", 0) && !duo_value_find(table, "none", 0));
    duo_values_clear(table);
    assert(!duo_value_find(table, "title", 0));
    char key[16];
    for (int i = 0; i < DUO_VALUES; ++i) { snprintf(key, sizeof key, "k%d", i); assert(number(key, i)); }
    assert(!number("full", 1) && duo_value_find(table, "k4095", 0)->integer == 4095);
    duo_values_clear(table);
    return 0;
}
