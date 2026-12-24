typedef struct {
    char b;
    long long x;
    double f;
    struct {
        long long y;
        int i;
    } p;
    short s;
} Mixed;
typedef struct {
    long long a[4];
} Four;
typedef struct {
    long long a[2][3];
} Nested;

Mixed mixed(long long, char, double);
long long call_mixed(long long);
Four four(long long);
Four tail(long long);
Nested nested(long long);

Mixed c_mixed(long long x) { return (Mixed){1, x, 6.0, {x + 1, 4}, 5}; }

int main(void) {
    Mixed m = mixed(3, 2, 1.5);
    if (m.b != 2 || m.x != 3 || m.f != 1.5 || m.p.y != 4 || m.p.i != 7 || m.s != 9) return 1;
    if (call_mixed(2) != 1 + 20 + 300 + 4000 + 50000 + 600000) return 2;
    Four f = four(5);
    if (f.a[0] != 5 || f.a[1] != 6 || f.a[2] != 7 || f.a[3] != 25) return 3;
    Four t = tail(5);
    if (t.a[0] != 6 || t.a[1] != 7 || t.a[2] != 8 || t.a[3] != 36) return 4;
    Nested n = nested(1);
    for (int i = 0; i != 6; ++i)
        if (n.a[i / 3][i % 3] != i + 1) return 5;
    return 0;
}
