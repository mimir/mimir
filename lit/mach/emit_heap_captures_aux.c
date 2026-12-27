double kinds(signed char, short, long long, float, double, float*);
int slots(int);
int shots(int);
int c_step(int x) { return x + 1; }
double c_half(double x) { return x / 2; }
#define CHECK(e) \
    if (!(e)) return __LINE__
int main() {
    float v[4] __attribute__((aligned(16))) = {1, 2, 3, 4};
    CHECK(kinds(-3, -300, 1ll << 40, 0.5f, 3, v) == (double)(1ll << 40) - 303 + 7 + 1000 + 1.5 + 0.5);
    CHECK(v[0] == 2 && v[1] == 6 && v[2] == 12 && v[3] == 20);
    CHECK(kinds(2, -300, 5, 0.5f, 3, v) == 5 + 2 - 300 + 7 + 1.5 + 0.5);
    CHECK(v[0] == 6 && v[1] == 42 && v[2] == 156 && v[3] == 420);
    CHECK(slots(0) == 201);
    CHECK(slots(3) == 1615);
    CHECK(shots(3) == 4 * 8 * 100 + 3);
    return 0;
}
