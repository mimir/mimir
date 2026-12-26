#include <stddef.h>

void gather4(const int*, int* const*, int*);
void gather2(const int*, double* const*, double*);
void scatter4(const int*, int* const*, const int*);

int main(void) {
    int a[4]    = {1, 2, 3, 4};
    double d[2] = {1.5, 2.5};
    for (int m = 0; m != 16; ++m) {
        int p[4], out[4], b[2] = {-1, -2}, want[2] = {-1, -2}, xs[4] = {10, 20, 30, 40};
        int *ps[4], *qs[4];
        for (int i = 0; i != 4; ++i) {
            p[i]  = m >> i & 1;
            ps[i] = p[i] ? &a[3 - i] : (int*)(size_t)(8 * i);
            qs[i] = p[i] ? &b[i & 1] : (int*)(size_t)(8 * i);
            if (p[i]) want[i & 1] = xs[i];
        }
        gather4(p, ps, out);
        for (int i = 0; i != 4; ++i)
            if (out[i] != (p[i] ? 4 - i : 7)) return 1 + i;

        scatter4(p, qs, xs);
        if (b[0] != want[0] || b[1] != want[1]) return 10;

        double* ds[2] = {p[0] ? &d[1] : NULL, p[1] ? &d[0] : NULL};
        double res[2];
        gather2(p, ds, res);
        if (res[0] != (p[0] ? 2.5 : 7.0) || res[1] != (p[1] ? 1.5 : 7.0)) return 20;
    }
    return 0;
}
