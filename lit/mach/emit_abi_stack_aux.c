typedef struct {
    long long x, y;
} LL;
typedef struct {
    double x, y;
} DD;
typedef struct {
    long long a, b, c;
} Big;

#define INT5(name) long long name(long long a, long long b, long long c, long long d, long long e, LL p, long long z)
#define INT7(name)                                                                                                  \
    long long name(long long a, long long b, long long c, long long d, long long e, long long f, long long g, LL p, \
                   long long z)
#define BIG4(name) Big name(long long a, long long b, long long c, long long d, LL p, long long z)
#define FLOAT7(name) \
    long long name(double a, double b, double c, double d, double e, double f, double g, DD p, double y, long long i)

INT5(int5);
INT7(int7);
BIG4(big4);
FLOAT7(float7);
long long call_int5(long long);
long long call_int7(long long);
long long call_big4(long long);
long long call_float7(double, long long);

INT5(c_int5) { return a + b + c + d + e + 10 * p.x + 100 * p.y + 1000 * z; }
INT7(c_int7) { return a + b + c + d + e + f + g + 10 * p.x + 100 * p.y + 1000 * z; }
BIG4(c_big4) { return (Big){a + b + c + d, p.x + 10 * p.y, z}; }
FLOAT7(c_float7) { return a + b + c + d + e + f + g + 10 * p.x + 100 * p.y + 1000 * y + 10000 * i; }

/// Each failed check sets its own bit of the exit code.
int main(void) {
    LL p      = {2, 3};
    DD q      = {2, 3};
    int fails = 0;
    fails |= (int5(1, 1, 1, 1, 1, p, 4) != 4325) << 0;
    fails |= (int7(1, 1, 1, 1, 1, 1, 1, p, 4) != 4327) << 1;
    Big b = big4(1, 1, 1, 1, p, 4);
    fails |= (b.a != 4 || b.b != 32 || b.c != 4) << 2;
    fails |= (float7(1, 1, 1, 1, 1, 1, 1, q, 4, 5) != 54327) << 3;
    fails |= (call_int5(1) != 4325) << 4;
    fails |= (call_int7(1) != 4327) << 5;
    fails |= (call_big4(1) != 4324) << 6;
    fails |= (call_float7(1, 5) != 54327) << 7;
    return fails;
}
