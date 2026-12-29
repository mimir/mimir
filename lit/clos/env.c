#include "driver.h"

int main(void) {
    RUN(env_scalar, 1, 3);
    RUN(env_many_captures, 1, 3);
    RUN(env_mixed_widths, 1, 3);
    RUN(env_partial_tuple, 1, 3);
    RUN(env_whole_aggregate, 1, 3);
    RUN(env_deep_extract, 1, 3);
    RUN(env_dyn_idx, 1, 3);
    RUN(env_captured_idx, 1, 3);
    RUN(env_captured_pairs, 1, 2);
    RUN(env_by_value, 1, 3);
    RUN(env_pointer_sees_update, 1, 3);
    RUN(env_effect_once, 1, 3);
    RUN(env_empty, 21, 23);
    RUN(env_transitive, 1, 2);
    RUN(env_two_instances, 1, 3);
    RUN(env_loop_iterations, 1, 3);
    RUN(env_captured_closure, 1, 3);
    RUN(env_known_helper, 1, 3);
    RUN(env_shared_helper, 1, 3);
    RUN(env_closure_in_known, 1, 2);
    RUN(env_eta_tuple, 1, 3);
    return 0;
}
