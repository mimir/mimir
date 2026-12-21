// Driver of matmul.mim: `matmul_main M K R` multiplies an M x K by a K x 8 matrix R times.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

extern float* mm(uint64_t m, uint64_t k, float* a, float* b);

int main(int argc, char** argv) {
    uint64_t m = argc > 1 ? strtoull(argv[1], 0, 10) : 8;
    uint64_t k = argc > 2 ? strtoull(argv[2], 0, 10) : 8;
    uint64_t r = argc > 3 ? strtoull(argv[3], 0, 10) : 2000000;
    float* a   = malloc(m * k * sizeof(float));
    float* b   = malloc(k * 8 * sizeof(float));
    for (uint64_t i = 0; i != m * k; ++i)
        a[i] = (float)(i % 7) - 3.f;
    for (uint64_t i = 0; i != k * 8; ++i)
        b[i] = (float)(i % 5) - 2.f;

    double sum = 0;
    for (uint64_t i = 0; i != r; ++i) {
        a[i % (m * k)] += 1.f;
        float* c = mm(m, k, a, b);
        sum += c[i % (m * 8)];
        free(c);
    }
    printf("%.1f\n", sum);
    return 0;
}
