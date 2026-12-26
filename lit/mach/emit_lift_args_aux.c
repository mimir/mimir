int find(int*, int, int);
double nest(int, int, int, int, double, double);
int sum(int, int);

int c_step(int x) { return x + 1; }

static int a, b, c, d;
static double x, y;
static double inner(int j, int i) { return j == 0 ? x + (a + b * i + c * d) : inner(j - 1, i) * y + (i + d); }
static double outer(int i) { return i == 0 ? y : inner(i, i) + outer(i - 1); }

#define CHECK(e) \
    if (!(e)) return __LINE__
int main() {
    int v[] = {5, 3, 8, 1, 9, 2, 7};
    CHECK(find(v, 7, 5) == 1);
    CHECK(find(v, 7, 9) == 5);
    CHECK(find(v, 7, 7) == 7);
    CHECK(find(v, 7, 4) == 0);

    a = 3, b = 4, c = 5, d = 6, x = 1.5, y = 2.0;
    CHECK(nest(a, b, c, d, x, y) == outer(a));
    CHECK(nest(77, b, c, d, x, y) == y + (77 - b + c + d));

    CHECK(sum(3, 2) == 3 + 2 * (4 + 3 + 2));
    CHECK(sum(200, 2) == 1002);
    return 0;
}
