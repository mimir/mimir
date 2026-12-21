// Driver for emit_stack_args.mim: passes arguments beyond the argument registers on the stack.
long ints(long, long, long, long, long, long, long, long);
double floats(double, double, double, double, double, double, double, double, double);
long realigned(long,
               long,
               long,
               long,
               long,
               long,
               long,
               long,
               double,
               double,
               double,
               double,
               double,
               double,
               double,
               double,
               double);
void realigned_tail(long, long, long, long, long, long, long, long, float);
long twice(long x) { return 2 * x; }
static long sunk;
void sink(long a, long b, long c, long d, long e, long f, long g, long h) {
    sunk = a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h;
}

int main(void) {
    if (ints(1, 2, 3, 4, 5, 6, 7, 8) != 1 + 2 + 3 + 4 + 5 + 6 + 3 * 7 + 5 * 8) return 1;
    if (floats(0.5, 1, 2, 3, 4, 5, 6, 7, 8.25) != 7.75) return 2;
    if (realigned(1, 0, 0, 0, 0, 0, 7, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0.5) != 18 * 2 * (8 + 4) + 1) return 3;
    realigned_tail(1, 2, 3, 4, 5, 6, 7, 8, 0.5f);
    if (sunk != 8 + 2 * 7 + 3 * 6 + 4 * 5 + 5 * 4 + 6 * 3 + 7 * 2 + 8 * (3078 + 1)) return 4;
    return 0;
}
