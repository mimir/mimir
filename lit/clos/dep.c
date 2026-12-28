#include "driver.h"

// The externs of dep.mim; `n: Nat` and `Idx n` are `long`, arrays and slots of closures are pointers.
int dep_forward_telescope_run(long n, long i, int x);
int dep_lifted_var_run(long n, int* arr, long i);
int dep_two_lifted_vars_run(long n, long k, long i, long j);
int dep_same_type_two_envs_run(long n, int a);
int dep_returned_dependent_run(long n, int* arr, long i);
void put(long n, int* arr, void** out);
int take(long n, void** slot, long i);
int dep_roundtrip_run(long n, int* arr, long i);
void store_ident(long n, void** out);
long call_stored_ident(long n, void** slot, long i);
long call_ident(long n, long i);
int dep_computed_type_run(long n, int* arr);
void store_dbl(long n, void** out);
long call_dbl(long n, void** slot, long i);
int dep_env_telescope_run(long n, int* a, int* b);
int dep_argv_run(int argc, char** argv);
int dep_ret_cont_dependent_run(long n, int x);
void scale(long n, int* arr, int factor);
void scale_twice(long n, int* arr, int factor);

int dep_forward_telescope(int argc) { return dep_forward_telescope_run(argc + 5, argc + 2, argc); }

int dep_lifted_var(int argc) {
    int arr[4] = {argc + 10, argc + 20, argc + 30, argc + 40};
    return dep_lifted_var_run(4, arr, argc - 1);
}

int dep_two_lifted_vars(int argc) { return dep_two_lifted_vars_run(5, 7, argc, argc + 2); }

int dep_same_type_two_envs(int argc) { return dep_same_type_two_envs_run(50, argc); }

int dep_returned_dependent(int argc) {
    int arr[4] = {argc + 10, argc + 20, argc + 30, argc + 40};
    return dep_returned_dependent_run(4, arr, argc - 1);
}

int dep_across_externs(int argc) {
    int arr[4] = {argc + 10, argc + 20, argc + 30, argc + 40};
    void* slot[2];
    put(4, arr, slot);
    return take(4, slot, argc - 1);
}

int dep_roundtrip(int argc) {
    int arr[4] = {argc + 10, argc + 20, argc + 30, argc + 40};
    return dep_roundtrip_run(4, arr, argc - 1);
}

int dep_type_only_fv(int argc) {
    void* slot[2];
    store_ident(8, slot);
    return (int)call_stored_ident(8, slot, argc) * 10 + (int)call_ident(8, argc);
}

int dep_computed_type(int argc) {
    int arr[4] = {1, 2, 3, argc + 20};
    return dep_computed_type_run(3, arr);
}

int dep_computed_closure_type(int argc) {
    void* slot[2];
    store_dbl(50, slot);
    return (int)call_dbl(50, slot, argc * 7);
}

int dep_env_telescope(int argc) {
    int a[4] = {argc, argc + 1, argc + 2, argc + 3};
    int b[4] = {argc, argc - 1, argc - 2, argc - 3};
    return dep_env_telescope_run(4, a, b);
}

int dep_argv(int argc) {
    char* argv[3] = {"dep", "A", "b"};
    return dep_argv_run(argc, argv);
}

int dep_ret_cont_dependent(int argc) { return dep_ret_cont_dependent_run(10, argc); }

int dep_loop(int argc) {
    int arr[4] = {1, 2, 3, 4};
    scale(4, arr, argc);
    scale_twice(4, arr, 2);
    return arr[0] + arr[1] + arr[2] + arr[3];
}

int main(void) {
    RUN(dep_dependent_result, 1, 3);
    RUN(dep_arg_dependent_result, 1, 3);
    RUN(dep_telescope_arg, 1, 3);
    RUN(dep_forward_telescope, 1, 3);
    RUN(dep_implicit, 1, 3);
    RUN(dep_lifted_var, 1, 3);
    RUN(dep_two_lifted_vars, 1, 3);
    RUN(dep_same_type_two_envs, 1, 3);
    RUN(dep_returned_dependent, 1, 3);
    RUN(dep_across_externs, 1, 3);
    RUN(dep_roundtrip, 1, 3);
    RUN(dep_type_only_fv, 1, 3);
    RUN(dep_computed_type, 1, 3);
    RUN(dep_computed_closure_type, 1, 3);
    RUN(dep_env_telescope, 1, 3);
    RUN(dep_argv, 2, 3);
    RUN(dep_ret_cont_dependent, 1, 3);
    RUN(dep_loop, 1, 3);
    return 0;
}
