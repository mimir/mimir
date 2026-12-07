// Driver for emit_call_stack_args.mim: receives and checks the arguments that Mim passes on the stack.
long ints8(long a, long b, long c, long d, long e, long f, long g, long h) {
    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h;
}

long ints7(long a, long b, long c, long d, long e, long f, int g) { return a + b + c + d + e + f + 100 * g; }

double mixed(long a,
             long b,
             long c,
             long d,
             long e,
             long f,
             long g,
             long h,
             double x0,
             double x1,
             double x2,
             double x3,
             double x4,
             double x5,
             double x6,
             double x7,
             long i,
             double x8,
             float y) {
    return (double)(a + b + c + d + e + f + g + h + i) + x0 + x1 + x2 + x3 + x4 + x5 + x6 + 10 * x7 + x8 + 4 * y;
}

long own(long, long, long, long, long, long, long, long, long, long);
long run(long, long, double);

int main(void) {
    long p = 10, q = 20;
    double x = 0.25;
    if (own(1, 2, 3, 4, 5, 6, 7, 8, 9, 10) != 385) return 1;
    long r1  = ints8(p, q, 3, 4, 5, 6, p + q, 0x123456789L);
    long r2  = ints7(p, q, p, q, p, q, -5);
    long r3  = own(r1, r2, p, q, r1, r2, p, q, r1, 7);
    double d = mixed(p, q, 1, 2, 3, 4, r3, -1, x, x, x, x, x, x, x, 2.5, q, x, 1.5f);
    if (run(p, q, x) != r1 + r2 + r3 + p + q + (long)d) return 2;
    return 0;
}
