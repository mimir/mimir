#include <stdio.h>
#include <string.h>

// A table of `N` elements, which an index `i` reads at `i - BIAS`.
#define N 300
#define TEST(T, I, n, BIAS, name)                                                              \
    void g_##name(const int*, const T*, const I*, T*);                                         \
    void s_##name(const int*, T*, const I*, const T*);                                         \
    static int name(void) {                                                                    \
        for (int r = 0; r != 40; ++r) {                                                        \
            T t[N], u[N], w[N], out[n], xs[n];                                                 \
            I is[n];                                                                           \
            int p[n];                                                                          \
            for (int i = 0; i != N; ++i)                                                       \
                t[i] = (T)(1000 + 3 * i), u[i] = w[i] = (T)i;                                  \
            for (int i = 0; i != n; ++i) {                                                     \
                p[i]  = r == 0 ? 0 : r == 1 ? 1 : rnd() & 1;                                   \
                is[i] = (I)(p[i] ? BIAS + rnd() % (r & 1 ? 256 : 5) : 250);                    \
                xs[i] = (T)(5000 + rnd() % 100);                                               \
                if (p[i]) w[is[i] - BIAS] = xs[i];                                             \
            }                                                                                  \
            g_##name(p, (const T*)((size_t)t - BIAS * sizeof(T)), is, out);                    \
            for (int i = 0; i != n; ++i)                                                       \
                if (out[i] != (p[i] ? t[is[i] - BIAS] : (T)7)) return printf("g_" #name "\n"); \
            s_##name(p, (T*)((size_t)u - BIAS * sizeof(T)), is, xs);                           \
            if (memcmp(u, w, sizeof(u))) return printf("s_" #name "\n");                       \
        }                                                                                      \
        return 0;                                                                              \
    }

static unsigned rnd(void) {
    static unsigned x = 1;
    x                 = x * 1103515245u + 12345u;
    return x >> 16;
}

TEST(int, unsigned short, 4, 65000ull, i32_u16_4)
TEST(int, unsigned, 4, 4294960000ull, i32_u32_4)
TEST(float, unsigned short, 8, 0ull, f32_k_8)
TEST(float, unsigned, 16, 99000ull, f32_m_16)
TEST(float, unsigned long long, 8, (1ull << 40), f32_u64_8)
TEST(long long, unsigned char, 8, 0ull, i64_u8_8)
TEST(long long, unsigned short, 16, 0ull, i64_k_16)
TEST(long long, unsigned long long, 8, (1ull << 40), i64_u64_8)
TEST(double, unsigned, 4, 4294960000ull, f64_u32_4)
TEST(double, unsigned, 4, 99000ull, f64_m_4)

void a8(const float*, const int*, float*);
void a4(const long long*, const int*, long long*);
void same(const int*, const int*, int*);
void lanes(const int*, float* const*, float, float, float, float);

static int rest(void) {
    static const int is[8] = {5, 3, 99, 0, 7, 3, 2, 50};
    float t[100], o[8], s[2] = {0, 0};
    long long l[100], q[4];
    int k[100], r[8];
    for (int i = 0; i != 100; ++i)
        t[i] = (float)(i * 2), l[i] = i * 3, k[i] = i * 5;
    a8(t, is, o);
    a4(l, is, q);
    same(k, is, r);
    for (int i = 0; i != 8; ++i) {
        if (o[i] != (float)(is[i] * 2)) return printf("a8\n");
        if (i < 4 && q[i] != is[i] * 3) return printf("a4\n");
        if (r[i] != (is[i] == 3 ? 3 : is[i] * 10)) return printf("same\n");
    }
    const int p[4]     = {1, 0, 1, 1};
    float* const ps[4] = {&s[0], NULL, &s[1], &s[0]};
    lanes(p, ps, 1.f, 2.f, 3.f, 4.f);
    return s[0] != 4.f || s[1] != 3.f ? printf("lanes\n") : 0;
}

int main(void) {
    return !!i32_u16_4() + !!f32_k_8() + !!f32_m_16() + !!i32_u32_4() + !!f32_u64_8() + !!i64_u8_8() + !!f64_m_4()
         + !!f64_u32_4() + !!i64_u64_8() + !!i64_k_16() + !!rest();
}
