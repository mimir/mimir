int range(int);
int same(int (*)[3], int, int (*)[3], int);
#define CHECK(e) \
    if (!(e)) return __LINE__
int main() {
    CHECK(range(0) == 0);
    CHECK(range(10) == 45);
    CHECK(range(20000) == 199990000);
    /* 1 2 3 4 5 as a list to the right, to the left, and balanced */
    int a[16][3] = {{0}, {0, 1, 2}, {0, 2, 3}, {0, 3, 4}, {0, 4, 5}, {0, 5, 0}};
    int b[16][3] = {{0}, {0, 1, 0}, {1, 2, 0}, {2, 3, 0}, {3, 4, 0}, {4, 5, 0}};
    int c[16][3] = {{0}, {2, 3, 4}, {3, 2, 0}, {0, 1, 0}, {0, 4, 5}, {0, 5, 0}};
    CHECK(same(a, 1, b, 5) == 6);
    CHECK(same(a, 1, c, 1) == 6);
    CHECK(same(c, 1, b, 5) == 6);
    c[4][1] = 7;
    CHECK(same(a, 1, c, 1) == 0);
    CHECK(same(a, 1, b, 4) == 0);
    for (int i = 0; i != 1000; ++i)
        CHECK(same(a, 1, b, 5) == 6);
    return 0;
}
