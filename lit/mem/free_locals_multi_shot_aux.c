int twice(int);
int other(int);
int c_step(int x) { return x + 1; }

#define CHECK(e) \
    if (!(e)) return __LINE__
int main() {
    CHECK(twice(2) == 271);
    CHECK(twice(3) == 394);
    CHECK(other(3) == 4);
    return 0;
}
