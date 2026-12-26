int pow_(int, int);
int count(int);
int again(int, int);
int even(int, int, int);

int c_step(int x) { return x + 1; }

static int od(int n, int a, int b);
static int ev(int n, int a, int b) { return n == 0 ? a : od(n - 1, a, b) + 1; }
static int od(int n, int a, int b) { return n == 0 ? b : ev(n - 1, a, b) + a; }

#define CHECK(e) \
    if (!(e)) return __LINE__
int main() {
    CHECK(pow_(3, 4) == 81);
    CHECK(count(90) == (100 + 90) * (101 + 90));
    CHECK(again(5, 0) == 30);
    CHECK(again(1000000, 3) == 6000000);
    CHECK(again(5, 70) == (71 + 72 + 73 + 74 + 75 + 76 + 77) + 7);
    CHECK(even(5, 7, 11) == ev(5, 7, 11));
    CHECK(even(8, 7, 11) == ev(8, 7, 11));
    return 0;
}
