int run(int);
static unsigned ref(int n) {
    unsigned s = 0;
    /* 3 runs first, then 1 and 2; 2 runs one round more */
    for (int i = 0; i != n; ++i) {
        s = s * 3 + 3;
        s = s * 3 + 1;
        s = s * 3 + 2;
    }
    return s * 3 + 2;
}
#define CHECK(e) \
    if (!(e)) return __LINE__
int main() {
    CHECK((unsigned)run(0) == ref(0));
    CHECK((unsigned)run(1) == ref(1));
    CHECK((unsigned)run(5) == ref(5));
    CHECK((unsigned)run(100000) == ref(100000));
    return 0;
}
