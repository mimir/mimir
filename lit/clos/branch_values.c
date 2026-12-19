#include "driver.h"

int main(void) {
    RUN(branch_values_loaded_and_block, 1, 3);
    RUN(branch_values_nested_mixed, 1, 3);
    RUN(branch_values_block_values, 1, 3);
    RUN(branch_values_param_and_block, 1, 3);
    RUN(branch_values_over_param, 1, 3);
    RUN(branch_values_tuple_also_first_class, 1, 3);
    RUN(branch_values_target_also_first_class, 1, 3);
    RUN(branch_values_captured_and_block, 1, 3);
    RUN(branch_values_outer_block, 1, 3);
    return 0;
}
