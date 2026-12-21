// Driver of cycle_tensor.mim: `S L P` does P products of S x S by S x 8 and one of L x L by L x 8, and prints both
// results.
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

static void product(uint64_t n) {
    float *a = matrix(n, n, 7), *b = matrix(n, 8, 5);
    float* c = mm(n, n, a, b);
    for (uint64_t i = 0; i != n * 8; ++i)
        printf("%.1f ", c[i]);
    printf("\n");
    free(a), free(b), free(c);
}

int main(int argc, char** argv) {
    uint64_t s = argc > 1 ? strtoull(argv[1], 0, 10) : 4;
    uint64_t l = argc > 2 ? strtoull(argv[2], 0, 10) : 16;
    uint64_t p = argc > 3 ? strtoull(argv[3], 0, 10) : 9;
    for (uint64_t i = 0; i != p; ++i)
        product(s);
    product(l);
    return 0;
}
