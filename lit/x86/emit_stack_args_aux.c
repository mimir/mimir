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
long twice(long x) { return 2 * x; }

int main(void) {
    if (ints(1, 2, 3, 4, 5, 6, 7, 8) != 1 + 2 + 3 + 4 + 5 + 6 + 3 * 7 + 5 * 8) return 1;
    if (floats(0.5, 1, 2, 3, 4, 5, 6, 7, 8.25) != 7.75) return 2;
    if (realigned(1, 0, 0, 0, 0, 0, 7, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0.5) != 18 * 2 * (8 + 4) + 1) return 3;
    return 0;
}
