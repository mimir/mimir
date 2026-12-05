typedef struct {
    float x, y, z, w;
} F4;
typedef struct {
    double x, y;
} D2;

F4 add_f4(F4, F4);
D2 mul_d2(D2, D2);
float call_c4(float);

F4 c_sub4(F4 a, F4 b) { return (F4){a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w}; }

/// Each failed check sets its own bit of the exit code.
int main(void) {
    int fails = 0;
    F4 v      = add_f4((F4){1, 2, 3, 4}, (F4){10, 20, 30, 40});
    fails |= !(v.x == 11 && v.y == 22 && v.z == 33 && v.w == 44) << 0;
    D2 d = mul_d2((D2){2, 3}, (D2){5, 7});
    fails |= !(d.x == 10 && d.y == 21) << 1;
    fails |= (call_c4(5) != 29) << 2;
    return fails;
}
