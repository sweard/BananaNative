#include "../android/duo_panes.h"
#include <assert.h>

int main(void) {
    duo_panes q = {.lock = PTHREAD_MUTEX_INITIALIZER};
    duo_panes_offer(&q, 17);
    assert(!duo_panes_next(&q));
    for (unsigned i = 1; i <= DUO_PANES + 10; i++) duo_panes_offer(&q, i);
    assert(!duo_panes_next(&q));
    duo_panes_offer(&q, 12345);
    for (unsigned i = 1; i <= DUO_PANES; i++) assert(duo_panes_next(&q) == i);
    assert(!duo_panes_next(&q));
    assert(duo_panes_next(&q) == 12345);
    duo_panes_offer(&q, 55);
    assert(!duo_panes_next(&q));
    duo_panes_stop(&q);
    assert(!duo_panes_next(&q));
    assert(!duo_panes_next(&q));
    return 0;
}
