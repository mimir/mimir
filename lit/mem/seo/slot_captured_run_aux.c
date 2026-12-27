int nested(int);
int later(void**, int);
int quad(int);
int choose(int);
int c_step(int x) { return x + 1; }

static int p;
static void f(int i) {
    if (i == 0) return;
    f(i - 1);
    p = p * 3 + i;
    f((i - 1) >> 1);
}

#define CHECK(e) \
    if (!(e)) return __LINE__
int main() {
    void* q;
    for (int i = 0; i != 7; ++i) {
        p = 1;
        f(i);
        int a = p;
        f(2);
        CHECK(nested(i) == a * 1000 + p);
    }
    CHECK(later(&q, 4) == 65);
    CHECK(quad(1) == 3107);
    CHECK(choose(5) == 5);
    CHECK(choose(1) == 1);
    CHECK(choose(0) == 0);
    return 0;
}
