typedef struct {
    long long a, b, c;
} Big;

Big args_big(long long, long long, long long, long long, long long, long long, long long, long long, long long);
long long call_args(long long);

Big c_args(long long a,
           long long b,
           long long c,
           long long d,
           long long e,
           long long f,
           long long g,
           long long h,
           long long i) {
    return (Big){a + 2 * b + 3 * c, d + 2 * e + 3 * f, g + 2 * h + 3 * i};
}

int main(void) {
    Big b = args_big(1, 2, 3, 4, 5, 6, 7, 8, 9);
    if (b.a != 14 || b.b != 32 || b.c != 50) return 1;
    return call_args(1) == 14 + 320 + 5000 ? 0 : 2;
}
