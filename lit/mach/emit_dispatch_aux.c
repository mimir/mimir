typedef int (*Fun)(int);

int blocks(char, int, Fun);
int calls(char, Fun, Fun);
int load(Fun*, char, int);
void store(Fun*, char, Fun);
void reverse(Fun*);

static int a(int x) { return x + 10; }
static int b(int x) { return x + 20; }
static int c(int x) { return x + 30; }
static int d(int x) { return x + 40; }

#define CHECK(e) \
    if (!(e)) return __LINE__
int main(void) {
    static const int block[] = {8, 21, 17, -10, 99};
    for (int i = 0; i != 5; ++i)
        CHECK(blocks(i, 7, a) == block[i]);
    static const int call[] = {24, 56, 34};
    for (int i = 0; i != 3; ++i)
        CHECK(calls(i, a, b) == call[i]);
    Fun f;
    static const int stored[] = {15, 6, 4};
    for (int i = 0; i != 3; ++i) {
        store(&f, i, a);
        CHECK(f(5) == stored[i]);
    }
    Fun fs[] = {a, b, c, d};
    for (int i = 0; i != 4; ++i)
        CHECK(load(fs, i, 1) == 11 + 10 * i);
    reverse(fs);
    for (int i = 0; i != 4; ++i)
        CHECK(load(fs, i, 1) == 41 - 10 * i);
    return 0;
}
