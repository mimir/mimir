void exit(int);

typedef int (*Fun)(int);
typedef struct {
    Fun f;
    int x;
} Clos;
typedef struct {
    long a, b, c;
} Big;
typedef long (*Many)(long, long, long, long, long, long, long, long, long);

int call_clos(Clos);
Clos make_clos(int);
long sum_big(Big (*)(long), long);
Big (*make_big(int))(long);
long call_many(Many, long);
int spread(int, void (*)(int, int, int, int, int, int, int, int, int, int));
int never(long, Big (*)(long));
int pass_big(long, void (*)(Big));
int count_big(long, void (*)(Big));
double call_mix(double (*)(double, int, float), double);

static int sub1(int x) { return x - 1; }
static Big big(long x) { return (Big){x, 2 * x, 3 * x}; }
static long many(long a, long b, long c, long d, long e, long f, long g, long h, long i) {
    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h + 9 * i;
}
static double mix(double x, int i, float y) { return x * i + y; }

int c_step(int x) { return x + 1; }
Big c_big(long x) { return (Big){x, x + 1, x + 2}; }
static void finish(int a, int b, int c, int d, int e, int f, int g, int h, int i, int j) {
    exit(a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h + 9 * i - 10 * j == 8 + 18 + 133 + 90 - 70 ? 0 : 1);
}
static Big fatal(long x) { exit(x == 8 ? 0 : 1); }
static void passed(Big b) { exit(b.a * 100 + b.b * 10 + b.c == 123 ? 0 : 1); }
static void counted(Big b) { exit(b.a * 100 + b.b * 10 + b.c == 234 ? 0 : 1); }

#define CHECK(e) \
    if (!(e)) return __LINE__
int main(int argc, char** argv) {
    CHECK(call_clos((Clos){sub1, 10}) == 9);
    Clos c = make_clos(5);
    CHECK(c.f(c.x) == 12);
    CHECK(call_clos(c) == 12);
    CHECK(sum_big(big, 1) == 1 + 20 + 300 + 1000);
    CHECK(make_big(0)(4).c == 6);
    CHECK(sum_big(make_big(0), 4) == 4 + 50 + 600 + 4000);
    long y = many(1, 2, 3, 4, 5, 6, 7, 9, 10);
    CHECK(call_many(many, 1) == many(9, 8, 7, 6, 5, 4, 3, y, 1));
    CHECK(call_mix(mix, 2.0) == 8.5);
    CHECK(spread(0, finish) == 1);
    switch (argc) {
        case 1: spread(8, finish);
        case 2: never(8, fatal);
        case 3: pass_big(1, passed);
        default: count_big(6, counted);
    }
    return 2;
}
