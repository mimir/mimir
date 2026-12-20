// Driver for emit_mem_arg.mim: structs that SysV passes in memory, in both directions.
typedef struct {
    long a, b, c;
} L3;
typedef struct {
    long u;
    double v;
    long w;
} LDL;
typedef struct {
    long a, b, c;
    signed char d;
} Odd;

long big(L3, long);
long mixed(long, long, long, long, long, long, LDL, long);
long odd(Odd);
long call_big(long);
void jump_big(long);
void forward(L3);

long c_big(L3 p, long x) { return p.a + 10 * p.b + 100 * p.c + 1000 * x; }
static long sunk;
void c_sink(L3 p) { sunk = p.a + 10 * p.b + 100 * p.c; }

/// Each failed check sets its own bit of the exit code.
int main(void) {
    int fails = 0;
    fails |= (big((L3){1, 2, 3}, 4) != 1 + 4 + 9 + 16) << 0;
    fails |= (mixed(1, 2, 3, 4, 5, 6, (LDL){7, 8.5, 9}, 3) != 21 + 70 + 800 + 9000 + 30000) << 1;
    fails |= (odd((Odd){1, 2, 3, -4}) != 2) << 2;
    fails |= (call_big(1) != 1 + 20 + 300 + 5000 + 1) << 3;
    jump_big(2);
    fails |= (sunk != 2 + 40 + 600) << 4;
    forward((L3){3, 4, 5});
    fails |= (sunk != 3 + 40 + 500) << 5;
    return fails;
}
