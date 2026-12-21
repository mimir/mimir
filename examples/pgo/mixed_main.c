// Driver of mixed.mim: `mixed_main S L P R` does R rounds of P products of S x S by S x 8 and one of L x L by L x 8.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

extern float* mm(uint64_t m, uint64_t k, float* a, float* b);

static float* matrix(uint64_t rows, uint64_t cols, int mod) {
    float* res = malloc(rows * cols * sizeof(float));
    for (uint64_t i = 0; i != rows * cols; ++i)
        res[i] = (float)(i % mod) - 2.f;
    return res;
}

static double product(uint64_t n, float* a, float* b, uint64_t i) {
    a[i % (n * n)] += 1.f;
    float* c   = mm(n, n, a, b);
    double res = c[i % (n * 8)];
    free(c);
    return res;
}

int main(int argc, char** argv) {
    uint64_t s = argc > 1 ? strtoull(argv[1], 0, 10) : 8;
    uint64_t l = argc > 2 ? strtoull(argv[2], 0, 10) : 256;
    uint64_t p = argc > 3 ? strtoull(argv[3], 0, 10) : 1000;
    uint64_t r = argc > 4 ? strtoull(argv[4], 0, 10) : 5000;
    float *sa = matrix(s, s, 7), *sb = matrix(s, 8, 5);
    float *la = matrix(l, l, 7), *lb = matrix(l, 8, 5);

    double sum = 0;
    for (uint64_t i = 0; i != r; ++i) {
        for (uint64_t j = 0; j != p; ++j)
            sum += product(s, sa, sb, i * p + j);
        sum += product(l, la, lb, i);
    }
    printf("%.1f\n", sum);
    return 0;
}
