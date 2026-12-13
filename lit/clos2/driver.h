// Shared by the C drivers of the lit/clos2 tests.
// RUN(f, a, b, ...) calls the case `int f(int)` once per argument and prints `f r_a r_b ...` on one line,
// which the test's OUT lines check.

#include <stdio.h>

#define RUN(f, ...)                                               \
    do {                                                          \
        int f(int);                                               \
        int args[] = {__VA_ARGS__};                               \
        printf("%s", #f);                                         \
        for (unsigned i = 0; i < sizeof args / sizeof *args; ++i) \
            printf(" %d", f(args[i]));                            \
        printf("\n");                                             \
        fflush(stdout);                                           \
    } while (0)
