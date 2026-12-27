int ints(int, int, int);
int retry(int);
int pingpong(int);
int loop(int);
int nested(int, int);
int choose(int);
int stored(int, int);
int slots(int);
int pass_return(int);
int twice(int, int);
int final(int, int);
int final0(int);

int c_step(int x) { return x + 1; }

#define CHECK(e) \
    if (!(e)) return __LINE__
int main(int argc, char** argv) {
    volatile int one = 1;
    int a = one + 1, b = one + 2, c = one + 3, d = one + 4, e = one + 5;

    CHECK(ints(2, 3, 4) == 7 * 2 + 12);
    CHECK(ints(2, 3, 100) == 1 + 2 + 3);
    CHECK(retry(5) == 705);
    CHECK(pingpong(0) == 27);
    CHECK(pingpong(3) == 27);
    CHECK(pingpong(4) == 27);
    CHECK(pingpong(5) == 17);
    CHECK(pingpong(6) == 17);
    CHECK(loop(9) == 7 * (0 + 1 + 2 + 3 + 4 + 5 + 6 + 7 + 8));
    CHECK(loop(1000000) == (int)(7 * 499999500000));
    CHECK(nested(4, 2) == 25);
    CHECK(choose(1) == 8);
    CHECK(choose(2) == 14);
    CHECK(choose(8) == -1);
    CHECK(stored(0, 5) == 12);
    CHECK(stored(1, 5) == 35);
    CHECK(slots(2) == 37);
    CHECK(slots(100) == 102);
    CHECK(pass_return(3) == 7);
    CHECK(pass_return(100) == 51);
    CHECK(twice(2, 3) == 717);
    CHECK(a == 2 && b == 3 && c == 4 && d == 5 && e == 6);

    if (argc == 2) return final(3, 30);
    if (argc == 3) return final0(3);
    return 0;
}
