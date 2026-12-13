#include "driver.h"

int main(void) {
    RUN(memory_across_externs, 1, 3);
    RUN(memory_overwrite, 1, 3);
    RUN(memory_array, 1, 2, 3);
    RUN(memory_in_struct, 1, 3);
    RUN(memory_same_closure_twice, 1, 3);
    RUN(memory_two_in_one_call, 1, 3);
    RUN(memory_counter, 1, 3);
    RUN(memory_effect_order, 1, 3);
    return 0;
}
