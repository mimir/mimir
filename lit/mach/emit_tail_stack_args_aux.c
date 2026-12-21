// Driver for emit_tail_stack_args.mim: `sink` records its arguments and returns to the caller of the Mim function.
static long got[10];

void sink(long a, long b, long c, long d, long e, long f, long g, long h, long i, long j) {
    got[0] = a, got[1] = b, got[2] = c, got[3] = d, got[4] = e;
    got[5] = f, got[6] = g, got[7] = h, got[8] = i, got[9] = j;
}

static int differs(long a, long b, long c, long d, long e, long f, long g, long h, long i, long j) {
    return got[0] != a || got[1] != b || got[2] != c || got[3] != d || got[4] != e || got[5] != f || got[6] != g
        || got[7] != h || got[8] != i || got[9] != j;
}

void swap10(long, long, long, long, long, long, long, long, long, long);
void lit10(long, long, long, long, long, long, long, long, long, long);
void grow(long, long, long, long, long, long);

int main(void) {
    swap10(1, 2, 3, 4, 5, 6, 7, 8, 9, 10);
    if (differs(10, 9, 8, 7, 6, 5, 4, 3, 12, 9)) return 1;
    lit10(1, 2, 3, 4, 5, 6, 7, 8, 9, 100);
    if (differs(1, 2, 3, 4, 5, 6, 7, 8, 0x123456789L, 91)) return 2;
    grow(1, 2, 3, 4, 5, 6);
    if (differs(6, 5, 4, 3, 2, 1, 3, 1, 2, 7)) return 3;
    return 0;
}
