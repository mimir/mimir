double join(int, int, double);
int vecs(float*, int);
double lits(int, double);
double aggr(int, double);

int c_step(int x) { return x + 1; }
double c_stepf(double x) { return x + 1.0; }

#define CHECK(e) \
    if (!(e)) return __LINE__
int main() {
    volatile double half = 0.5;
    double x = half + 1.0, y = half + 2.0, z = half + 3.0;

    CHECK(join(3, 10, 2.0) == 2.0 * 3.0 + 18.0);
    CHECK(join(100, 10, 2.0) == 2.0 * 3.0 + 11.0);

    float v[4] = {1, 2, 3, 4};
    CHECK(vecs(v, 2) == 7 && v[0] == 2 && v[1] == 8 && v[2] == 18 && v[3] == 32);
    CHECK(vecs(v, 100) == 1 && v[0] == 4 && v[1] == 16 && v[2] == 36 && v[3] == 64);

    double s = 2.0;
    for (int i = 0; i < 3; ++i)
        s = s * 1.25 + 1.0 + 7 * 1.25;
    CHECK(lits(3, 2.0) == s * 1.25);

    CHECK(aggr(3, 4.0) == 4.0 * 2.5 + 9.0);
    CHECK(aggr(100, 4.0) == 1.0);
    CHECK(x == 1.5 && y == 2.5 && z == 3.5);
    return 0;
}
