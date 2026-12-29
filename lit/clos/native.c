#include "driver.h"

int main(void) {
    RUN(native_only_capture, 1, 3);
    RUN(native_mixed_env, 1, 3);
    RUN(native_two_returns, 1, 3);
    RUN(native_no_payload, 1, 3);
    RUN(native_closure_payload, 1, 3);
    RUN(native_recursion, 0, 3, 1000);
    RUN(native_levels, 1, 5, 10);
    RUN(native_cont_loop, 1, 3);
    RUN(native_cont_captured, 0, 1, 4);
    RUN(native_cont_escapes, 1, 3);
    RUN(native_cont_both, 1, 3);
    RUN(native_closure_loop, 1, 1000000);
    return 0;
}
