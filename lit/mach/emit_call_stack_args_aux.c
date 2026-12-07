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

long ints20(long a,
            long b,
            long c,
            long d,
            long e,
            long f,
            long g,
            long h,
            long i,
            long j,
            long k,
            long l,
            long n,
            long o,
            long s,
            long t,
            long u,
            long v,
            long w,
            long z) {
    return a ^ b ^ c ^ d ^ e ^ f ^ g ^ h ^ i ^ j ^ k ^ l ^ n ^ o ^ s ^ t ^ u ^ v ^ w ^ z;
}

static long many(long a,
                 long b,
                 long c,
                 long d,
                 long e,
                 long f,
                 long g,
                 long h,
                 long i,
                 long j,
                 long k,
                 long l,
                 long n,
                 long o,
                 long s,
                 long t,
                 long u,
                 long v,
                 long w,
                 long z) {
    return ints20(a, b, c, d, e, f, g, h, i, j, k, l, n, o, s, t, u, v, w, z) + a + 2 * b + 3 * c + 4 * d + 5 * e
         + 6 * f + 7 * g + 8 * h + 9 * i + 10 * j + 11 * k + 12 * l + 13 * n + 14 * o + 15 * s + 16 * t + 17 * u
         + 18 * v + 19 * w + 20 * z;
}

long own(long, long, long, long, long, long, long, long, long, long);
long own20(long,
           long,
           long,
           long,
           long,
           long,
           long,
           long,
           long,
           long,
           long,
           long,
           long,
           long,
           long,
           long,
           long,
           long,
           long,
           long);
long run(long, long, double);
long run_known(long, long);

int main(void) {
    long p = 10, q = 20;
    double x = 0.25;
    if (own(1, 2, 3, 4, 5, 6, 7, 8, 9, 10) != 385) return 1;
    if (own20(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20) != 2870) return 4;
    long r1  = ints8(p, q, 3, 4, 5, 6, p + q, 0x123456789L);
    long r2  = ints7(p, q, p, q, p, q, -5);
    long r3  = own(r1, r2, p, q, r1, r2, p, q, r1, 7);
    double d = mixed(p, q, 1, 2, 3, 4, r3, -1, x, x, x, x, x, x, x, 2.5, q, x, 1.5f);
    if (run(p, q, x) != r1 + r2 + r3 + p + q + (long)d) return 2;
    long r = many(p, q, p + 1, q + 1, p + 2, q + 2, p + 3, q + 3, p + 4, q + 4, p + 5, q + 5, p + 6, q + 6, p + 7,
                  q + 7, p + 8, q + 8, p + 9, q + 9);
    long t = many(r, r + 1, r + 2, r + 3, r + 4, r + 5, r + 6, r + 7, r + 8, r + 9, r + 10, r + 11, r + 12, r + 13,
                  r + 14, r + 15, r + 16, r + 17, r + 18, r + 19);
    if (run_known(p, q) != r + t) return 3;
    return 0;
}
