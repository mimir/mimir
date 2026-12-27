int triple(int, int);
int c_step(int x) { return x + 1; }
#define CHECK(e) \
    if (!(e)) return __LINE__
int main() {
    CHECK(triple(5, 0) == 30406);
    CHECK(triple(4, 0) == 0);
    CHECK(triple(20, 0) == 30406);
    CHECK(triple(20, 1) == 51214);
    CHECK(triple(20, 2) == 60811);
    CHECK(triple(20, 5) == 121621);
    CHECK(triple(20, 6) == 0);
    return 0;
}
