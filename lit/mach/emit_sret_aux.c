typedef struct {
    long long a, b, c;
} Big;

typedef struct {
    double x[5];
} Floats;

Big make_big(long long);
long long call_big(long long);
Big twice_big(long long);
Big tail_big(long long);
Big div_big(Big, Big);
Floats floats(double);

Big c_big(long long x) { return (Big){x, x + 1, x + 2}; }

static int is(Big b, long long x, long long y, long long z) { return b.a == x && b.b == y && b.c == z; }

int main(void) {
    Floats f = floats(1.5);
    if (!is(make_big(3), 3, 4, 9)) return 1;
    if (call_big(5) != 18) return 2;
    if (!is(twice_big(5), 5, 8, 9)) return 3;
    if (!is(tail_big(5), 6, 7, 8)) return 4;
    if (!is(div_big((Big){20, 30, 40}, (Big){3, 5, 7}), 6, 6, 5)) return 5;
    return f.x[0] == 1.5 && f.x[1] == 2.5 && f.x[2] == 1.5 && f.x[3] == 2.5 && f.x[4] == 1.5 ? 0 : 6;
}
