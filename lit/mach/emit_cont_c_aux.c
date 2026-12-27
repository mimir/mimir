void exit(int);

typedef long long i64;
typedef struct {
    i64 a, b, c;
} Big;

/* A continuation is the address of a record that starts with the address of its code.
   It takes the address of the record first, and each component of an aggregate as an argument of its own. */
typedef void (*Finish)(void*, int, int, int, int, int, int, int, i64, i64, i64);
typedef void (*Passed)(void*, i64, i64, i64);
typedef void (*K)(void*, int);
typedef void (*Mixed)(void*, double, int, float, i64, i64);

int spread(int, Finish*);
int pass_big(i64, Passed*);
int count_big(i64, Passed*);
double catch (int, int, double);
double catch_mixed(int);
int through(int);

#if defined(__x86_64__)
#    define CLOBBER                                                                                               \
        __asm__ volatile("movq $-1, %%rbx; movq $-1, %%r12; movq $-1, %%r13; movq $-1, %%r14; movq $-1, %%r15" :: \
                             : "rbx", "r12", "r13", "r14", "r15")
#elif defined(__aarch64__)
#    define CLOBBER                                                                                                \
        __asm__ volatile("mov x19, #-1; mov x20, #-1; mov x21, #-1; mov x22, #-1; mov x23, #-1; mov x24, #-1;"     \
                         "mov x25, #-1; mov x26, #-1; mov x27, #-1; mov x28, #-1; fmov d8, #1.0; fmov d9, #1.0" :: \
                             : "x19", "x20", "x21", "x22", "x23", "x24", "x25", "x26", "x27", "x28", "d8", "d9")
#endif

static void finish(void* self, int a, int b, int c, int d, int e, int f, int g, i64 h, i64 i, i64 j);
static void passed(void* self, i64 a, i64 b, i64 c);
static void counted(void* self, i64 a, i64 b, i64 c);
static Finish finish_k = finish;
static Passed passed_k = passed, counted_k = counted;

static void finish(void* self, int a, int b, int c, int d, int e, int f, int g, i64 h, i64 i, i64 j) {
    i64 sum = a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h + 9 * i - 10 * j;
    exit(self == &finish_k && sum == 8 + 18 + 133 + 90 - 70 ? 0 : 1);
}
static void passed(void* self, i64 a, i64 b, i64 c) { exit(self == &passed_k && a * 100 + b * 10 + c == 123 ? 0 : 1); }
static void counted(void* self, i64 a, i64 b, i64 c) {
    exit(self == &counted_k && a * 100 + b * 10 + c == 234 ? 0 : 1);
}

int c_step(int x) { return x + 1; }
Big c_big(i64 x) { return (Big){x, x + 1, x + 2}; }

int c_throw(int x, K* k) {
    CLOBBER;
    if (x > 2) (*k)(k, x * 10);
    return x;
}
int c_mixed(Mixed* k) {
    CLOBBER;
    (*k)(k, 1.5, 3, 0.25f, 9, 7);
    return 0;
}
int c_with(int (*f)(K*), K* k) {
    CLOBBER;
    return f(k) + 1000;
}

#define CHECK(e) \
    if (!(e)) return __LINE__
int main(int argc, char** argv) {
    volatile int one     = 1;
    volatile double half = 0.5;
    int a = one + 1, b = one + 2, c = one + 3, d = one + 4;
    double x = half + 1.0, y = half + 2.0;

    CHECK(spread(0, &finish_k) == 1);
    CHECK(catch (2, 3, 0.5) == 0.5 - 8.0);
    CHECK(catch (3, 4, 0.5) == 0.5 + 94.0);
    CHECK(catch_mixed(4) == 1.5 * 14 + 0.25);
    CHECK(through(7) == 107);
    CHECK(a == 2 && b == 3 && c == 4 && d == 5 && x == 1.5 && y == 2.5);

    switch (argc) {
        case 1: spread(8, &finish_k);
        case 2: pass_big(1, &passed_k);
        default: count_big(6, &counted_k);
    }
    return 2;
}
