typedef struct {
    int a, b;
} II;
typedef struct {
    int a;
    signed char c;
    long l;
} ICL;
typedef struct {
    long l;
    int i;
} LI;
typedef struct {
    long l;
    _Bool b;
} LB;
typedef struct {
    long l;
    float f;
} LF;
typedef struct {
    float f;
    long l;
} FL;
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
long pick_lib(LI, LB);
FL swap_lf(LF);
long call_c_mixed(long, int, _Bool);
double dot_dd(DD, DD);
F4 scale_f4(F4, float);
LD swap_ld(LD);
DDD rotate_ddd(DDD);
long call_c(int);

II c_pair(int a, int b) { return (II){a, b}; }
long c_pick_lib(LI p, LB q) { return (unsigned)p.i + (q.b ? q.l : p.l); }
FL c_swap_lf(LF p) { return (FL){p.f * 2, p.l}; }
double c_dot(DD p, DD q) { return p.x * q.x + p.y * q.y; }

/// The padding of these structs is garbage.
static union {
    long words[2];
    LI li;
    LB lb;
    LF lf;
} volatile u1 = {{-1, -1}}, u2 = {{-1, -1}}, u3 = {{-1, -1}};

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
    u1.li.l = 40, u1.li.i = -2, u2.lb.l = 50, u2.lb.b = 0;
    fails |= (pick_lib(u1.li, u2.lb) != 4294967294 + 40) << 7;
    u2.lb.b = 1;
    fails |= (pick_lib(u1.li, u2.lb) != 4294967294 + 50) << 7;
    u3.lf.l = 9, u3.lf.f = 1.5f;
    FL f = swap_lf(u3.lf);
    fails |= !(f.f == 2.0f && f.l == 9) << 7;
    fails |= (call_c_mixed(30, 5, 0) != 45 || call_c_mixed(30, 5, 1) != 22) << 7;
    return fails;
}
