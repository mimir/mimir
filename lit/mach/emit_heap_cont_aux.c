int begin(void**, int, int);
int resume(void**, int);
int array(void**, int, int);
int c_step(int x) { return x + 1; }

/* The stack of `begin` is long overwritten by then. */
static int deep(void** p, int x, int n) {
    volatile int a[64];
    a[n] = n;
    return n == 0 ? resume(p, x) : deep(p, x, n - 1) + a[n];
}

#define CHECK(e) \
    if (!(e)) return __LINE__
int main() {
    void *p[2], *q[2], *ks[8];
    CHECK(begin(p, 3, 4) == 4);
    CHECK(begin(q, 5, 6) == 6);
    CHECK(resume(p, 10) == 35);
    CHECK(resume(q, 10) == 57);
    CHECK(deep(p, 2, 10) == 11 + 55);
    CHECK(resume(p, 10) == 35);
    CHECK(array(ks, 5, 3) == 503);
    CHECK(array(ks, 8, 0) == 800);
    return 0;
}
