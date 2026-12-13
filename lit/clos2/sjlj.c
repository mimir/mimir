#include "driver.h"

int main(int argc, char** argv) {
    (void)argv;
    if (argc > 1) {
        // The -O2 build: only the escapes without a payload slot, see sjlj.mim.
        RUN(sjlj_unused, 1, 3);
        RUN(sjlj_payload_none, 1, 3);
        RUN(sjlj_branch_to_captured_return_unit, 1, 3);
        return 0;
    }
    RUN(sjlj_escape, 1, 3);
    RUN(sjlj_shared, 1, 3);
    RUN(sjlj_unused, 1, 3);
    RUN(sjlj_known_block, 1, 3);
    RUN(sjlj_passed_as_return, 1, 3);
    RUN(sjlj_inside_procedure, 1, 3);
    RUN(sjlj_two_levels, 1, 3);
    RUN(sjlj_from_loop, 1, 3);
    RUN(sjlj_stored_return, 1, 3);
    RUN(sjlj_payload_none, 1, 3);
    RUN(sjlj_payload_two, 1, 3);
    RUN(sjlj_payload_closure, 1, 3);
    RUN(sjlj_dependent_payload, 1, 3);
    RUN(sjlj_branch_to_captured_return, 1, 3);
    RUN(sjlj_branch_to_captured_return_unit, 1, 3);
    return 0;
}
