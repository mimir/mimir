#include "driver.h"

int scale(int x, int y) { return 10 * x + y; }

static int digits;
void record(int d) { digits = 10 * digits + d; }
int recorded(void) {
    int r  = digits;
    digits = 0;
    return r;
}

int main(void) {
    RUN(call_many_args, 1, 3);
    RUN(call_multi_return, 1, 3);
    RUN(call_tuple_return, 1, 3);
    RUN(call_no_result, 1, 3);
    RUN(call_thunk, 1, 3);
    RUN(call_nullary, 1, 3);
    RUN(call_noreturn, 1, 3);
    RUN(call_fun_sugar, 1, 3);
    RUN(call_in_loop, 1, 3);
    RUN(call_known_and_first_class, 1, 3);
    RUN(call_ret_and_first_class, 1, 3);
    RUN(call_eta_wrapper, 1, 3);
    RUN(call_extern_first_class, 1, 3);
    RUN(call_c_function, 1, 3);
    RUN(call_c_ret_closure, 1, 3);
    RUN(call_c_ret_stored_block, 1, 3);
    RUN(call_closure_ret_closure, 1, 3);
    RUN(call_closure_param, 1, 3);
    RUN(call_closure_transformer, 1, 3);
    RUN(call_compose, 1, 3);
    RUN(call_returns_closure, 1, 3);
    RUN(call_returns_pair, 1, 3);
    RUN(call_select, 1, 3);
    return 0;
}
