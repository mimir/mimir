typedef struct {
    int a, b;
} II;
typedef struct {
    int a;
    signed char c;
    long l;
} ICL;
typedef struct {
    double x, y;
} DD;
typedef struct {
    float x, y, z, w;
} F4;
typedef struct {
    long l;
    double d;
} LD;

typedef struct {
    DD xy;
    double z;
} DDD;

int sum_ii(II);
long sum_icl(ICL);
double dot_dd(DD, DD);
F4 scale_f4(F4, float);
LD swap_ld(LD);
DDD rotate_ddd(DDD);
long call_c(int);

II c_pair(int a, int b) { return (II){a, b}; }
double c_dot(DD p, DD q) { return p.x * q.x + p.y * q.y; }

/// Each failed check sets its own bit of the exit code.
int main(void) {
    int fails = 0;
    fails |= (sum_ii((II){3, 4}) != 7) << 0;
    fails |= (sum_icl((ICL){1, -2, 100}) != 99) << 1;
    fails |= (dot_dd((DD){1, 2}, (DD){3, 4}) != 11) << 2;
    F4 v = scale_f4((F4){1, 2, 3, 4}, 2);
    fails |= !(v.x == 2 && v.y == 4 && v.z == 6 && v.w == 8) << 3;
    LD s = swap_ld((LD){5, 7.0});
    fails |= !(s.l == 7 && s.d == 5.0) << 4;
    fails |= (call_c(5) != 36) << 5;
    DDD r = rotate_ddd((DDD){{1, 2}, 3});
    fails |= !(r.xy.x == 2 && r.xy.y == 3 && r.z == 1) << 6;
    return fails;
}
