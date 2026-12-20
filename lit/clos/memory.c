#include "driver.h"

static int pushed;

void memory_push(int i) { pushed = 10 * pushed + i; }

int memory_pushed(void) {
    int r  = pushed;
    pushed = 0;
    return r;
}

int main(void) {
    RUN(memory_across_externs, 1, 3);
    RUN(memory_overwrite, 1, 3);
    RUN(memory_array, 1, 2, 3);
    RUN(memory_in_struct, 1, 3);
    RUN(memory_same_closure_twice, 1, 3);
    RUN(memory_two_in_one_call, 1, 3);
    RUN(memory_counter, 1, 3);
    RUN(memory_effect_order, 1, 3);
    RUN(memory_pullback_chain, 1, 3);
    RUN(memory_pullback_through_c, 1, 3);
    return 0;
}
