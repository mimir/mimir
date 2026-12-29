typedef long long I64;
typedef I64 (*F)(I64, I64);
typedef I64 (*G)(I64, I64, I64, I64, I64, I64, I64, I64, I64, I64);

I64 apply(F, I64, I64);
I64 ping(I64, I64);
I64 pong(I64, I64);
I64 swap10(I64, I64, I64, I64, I64, I64, I64, I64, I64, I64);
I64 swap10_by(I64, I64, I64, I64, I64, I64, I64, I64, I64, G);
I64 grow(I64, I64);
I64 slot(I64);
I64 throws(I64, I64);

F pick(I64 n) { return n & 1 ? ping : pong; }

static I64 sub(I64 a, I64 b) { return a - b; }

I64 sum10(I64 a, I64 b, I64 c, I64 d, I64 e, I64 f, I64 g, I64 h, I64 i, I64 j) {
    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h + 9 * i + 10 * j;
}

I64 peek(I64* p) {
    volatile char a[64];
    for (int i = 0; i != 64; ++i)
        a[i] = 77;
    return *p + a[5];
}

/// A `Cn` that never returns is the address of a record that starts with the address of its code.
typedef struct Cont {
    void (*code)(struct Cont*, I64);
} Cont;

I64 either(I64 a, Cont* k) {
    if (a > 10) k->code(k, a);
    return a;
}

int main(void) {
    I64 n = 1000000, acc = 1;
    for (I64 i = n, odd = 1; i != 0; odd = i & 1, --i)
        acc = odd ? acc + i : acc ^ i;
    if (ping(n, 1) != acc) return 1;
    if (apply(sub, 3, 10) != 7) return 2;
    if (swap10(1, 2, 3, 4, 5, 6, 7, 8, 9, 10) != sum10(10, 9, 8, 7, 6, 5, 4, 3, 2, 1)) return 3;
    if (swap10_by(1, 2, 3, 4, 5, 6, 7, 8, 9, sum10) != sum10(9, 8, 7, 6, 5, 4, 3, 2, 1, 7)) return 4;
    if (grow(3, 5) != sum10(3, 5, 3, 5, 3, 5, 3, 5, 3, 5)) return 5;
    if (slot(5) != 82) return 6;
    if (throws(3, 7) != 3 || throws(11, 7) != 77) return 7;
    return 0;
}
