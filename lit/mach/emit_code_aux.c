typedef int (*Fn)(int);
typedef int (*Cmp)(const int*, const int*);

int twice(Fn, int);
Fn address(int);
int table(int, int);
int fib(int);
void sort(int*, int);

int c_neg(int x) { return -x; }
int c_apply(Fn f, int x) { return f(x); }
void c_sort(int* p, int n, Cmp cmp) {
    for (int i = 1; i < n; ++i)
        for (int j = i; j != 0 && cmp(p + j - 1, p + j) > 0; --j) {
            int x    = p[j];
            p[j]     = p[j - 1];
            p[j - 1] = x;
        }
}

static int sub1(int x) { return x - 1; }
#define CHECK(e) \
    if (!(e)) return __LINE__
int main(void) {
    CHECK(twice(sub1, 10) == 18);
    CHECK(address(0)(20) == 21);
    CHECK(address(1)(20) == 40);
    CHECK(address(2)(20) == -20);
    CHECK(twice(address(1), 5) == 30);
    CHECK(table(0, 7) == 10);
    CHECK(table(1, 7) == 50);
    CHECK(table(2, 7) == -5);
    CHECK(table(3, 7) == 13);
    CHECK(fib(15) == 610);
    int a[] = {3, 1, 4, 1, 5, 9, 2, 6};
    sort(a, 8);
    for (int i = 1; i != 8; ++i)
        CHECK(a[i - 1] >= a[i]);
    return 0;
}
