typedef long long I64;
typedef void (**K)(void*, I64);

void begin(I64, I64, I64, I64, I64, I64);
I64 maybe(I64, I64, I64);
void frame(I64, I64);

static K waiting;
static I64 res[10], left, count;

void await(K k, I64 n) {
    waiting = k;
    left    = n;
}
void finish(I64 a, I64 b, I64 c, I64 d, I64 e, I64 f, I64 g, I64 h, I64 i, I64 j) {
    I64 r[] = {a, b, c, d, e, f, g, h, i, j};
    for (int x = 0; x != 10; ++x)
        res[x] = r[x];
    waiting = 0;
    ++count;
}

/* what `even` and `odd` do to their arguments */
static I64 ref(I64 n, I64* a, I64 x) {
    I64 waits = 0;
    while (1) {
        if (n == 0) {
            a[9] += a[10] * a[11];
            return waits;
        }
        I64 o[] = {a[1] + x, a[2], a[3], a[4], a[5], a[6], a[7], a[8] + a[9], a[10] ^ a[11], a[0]};
        ++waits, ++x, --n;
        if (n == 0) {
            for (int i = 0; i != 10; ++i)
                a[i] = o[9 - i];
            return waits;
        }
        int direct = (n & 3) == 1;
        I64 e[]
            = {o[9], o[0], o[1], o[2], o[3], o[4], direct ? o[5] : o[5] + x, o[6], o[7], o[8], n, direct ? o[0] : x};
        if (!direct) ++waits, ++x;
        --n;
        for (int i = 0; i != 12; ++i)
            a[i] = e[i];
    }
}

#define CHECK(e) \
    if (!(e)) return __LINE__
int main(int argc, char** argv) {
    /* live across each call in registers that the callee has to save */
    I64 p = argc, q = argc * 3, r = argc * 5, s = argc * 7, t = argc * 11;
    for (I64 n = 0; n != 12; ++n) {
        I64 a[] = {p, q, r, s, t, 1, 2, 3, 4, 5, 6, 7}, x = 0;
        begin(n, p, q, r, s, t);
        while (waiting)
            (*waiting)(waiting, x++);
        CHECK(ref(n, a, 0) == x);
        for (int i = 0; i != 10; ++i)
            CHECK(res[i] == a[i]);
        CHECK(count == n + 1);
    }
    begin(1000001, p, q, r, s, t);
    for (I64 x = 0; waiting; ++x)
        (*waiting)(waiting, x & 1);
    CHECK(count == 13);

    CHECK(maybe(1, q, r) == 15);
    maybe(0, q, r);
    CHECK(count == 14 && res[0] == 8 && res[1] == r && res[2] == q && res[9] == 0);
    frame(4, q);
    CHECK(count == 15 && res[0] == q && res[1] == 4 && res[4] == 7 && res[5] == 4 && res[6] == 0 && res[9] == 3);
    frame(1000001, q);
    CHECK(count == 16 && res[0] == q + 1);
    CHECK(p + q + r + s + t == 27 * argc);
    return 0;
}
