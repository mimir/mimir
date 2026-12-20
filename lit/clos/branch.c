#include "driver.h"

int main(void) {
    RUN(branch_blocks, 1, 3);
    RUN(branch_switch, 1, 3);
    RUN(branch_duplicate_target, 1, 3);
    RUN(branch_nested, 1, 3);
    RUN(branch_shared_tuple, 1, 3);
    RUN(branch_select_functions, 1, 3);
    RUN(branch_target_also_called, 1, 3);
    RUN(branch_target_also_return, 1, 3);
    RUN(branch_with_args, 1, 3);
    RUN(branch_in_closure, 1, 3);
    RUN(branch_in_known_helper, 1, 3);
    RUN(branch_to_own_return, 1, 3);
    RUN(branch_to_own_return_unit, 1, 3);
    RUN(branch_long_loop, 1, 3);
    RUN(branch_affine_loop, 1, 3);
    RUN(branch_return_as_branch, 1, 3);
    return 0;
}
