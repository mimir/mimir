#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

// The active lanes end right before, or start right after, a page without access.
#define TEST(s, T, n)                                                                           \
    void load_##s(const int*, const T*, T*);                                                    \
    void store_##s(const int*, T*, const T*);                                                   \
    static int test_##s(char* page, long size) {                                                \
        int errs = 0;                                                                           \
        for (int k = 0; k <= n; ++k)                                                            \
            for (int front = 0; front != 2; ++front) {                                          \
                int p[n];                                                                       \
                T xs[n], out[n];                                                                \
                T* t = front ? (T*)(page + size) - k : (T*)page - (n - k);                      \
                for (int i = 0; i != n; ++i) {                                                  \
                    p[i]  = (front ? i < k : i >= n - k) && i % 3 != 1;                         \
                    xs[i] = (T)(60 + i);                                                        \
                    if (front ? i < k : i >= n - k) t[i] = (T)(i + 1);                          \
                }                                                                               \
                load_##s(p, t, out);                                                            \
                for (int i = 0; i != n; ++i)                                                    \
                    errs += out[i] != (p[i] ? (T)(i + 1) : (T)7);                               \
                store_##s(p, t, xs);                                                            \
                for (int i = 0; i != n; ++i)                                                    \
                    if (front ? i < k : i >= n - k) errs += t[i] != (T)(p[i] ? 60 + i : i + 1); \
            }                                                                                   \
        if (errs) printf("%s: %d\n", #s, errs);                                                 \
        return errs;                                                                            \
    }

#ifdef WIDE
#    define REV(s, T, n)                                      \
        void rev_##s(const int*, const T*, T*);               \
        static int test_rev_##s(void) {                       \
            int errs = 0;                                     \
            int p[n];                                         \
            T t[n], out[n];                                   \
            for (int i = 0; i != n; ++i)                      \
                p[i] = i % 3 != 1, t[i] = (T)(i + 1);         \
            rev_##s(p, t, out);                               \
            for (int i = 0; i != n; ++i)                      \
                errs += out[i] != (p[i] ? (T)(n - i) : (T)7); \
            return errs;                                      \
        }

#    if WIDE == 64
TEST(i8_64, signed char, 64)
REV(i8_64, signed char, 64)
#    else
TEST(i8_32, signed char, 32)
REV(i16_32, short, 32)
REV(i8_32, signed char, 32)
#    endif
#else
TEST(f32_4, float, 4)
TEST(f32_8, float, 8)
TEST(f32_16, float, 16)
TEST(f64_2, double, 2)
TEST(f64_4, double, 4)
TEST(i32_12, int, 12)
TEST(i32_8, int, 8)
TEST(i64_4, long long, 4)
TEST(i8_16, signed char, 16)
TEST(i16_8, short, 8)
TEST(i16_16, short, 16)
TEST(i16_32, short, 32)

void all_f32_8(const int*, const float*, float*);
void blend_i32_8(const int*, const int*, int*);
void update_i32_8(const int*, int*, const int*);
#endif

int main() {
    long size  = sysconf(_SC_PAGESIZE);
    char* page = mmap(0, 3 * size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED || mprotect(page, size, PROT_NONE) || mprotect(page + 2 * size, size, PROT_NONE)) return 2;
    page += size;

    int errs = 0;
#if defined(WIDE) && WIDE == 64
    errs += test_i8_64(page, size);
    errs += test_rev_i8_64();
#elif defined(WIDE)
    errs += test_i8_32(page, size);
    errs += test_rev_i16_32();
    errs += test_rev_i8_32();
#else
    errs += test_f32_4(page, size);
    errs += test_f32_8(page, size);
    errs += test_f32_16(page, size);
    errs += test_f64_2(page, size);
    errs += test_f64_4(page, size);
    errs += test_i32_12(page, size);
    errs += test_i32_8(page, size);
    errs += test_i64_4(page, size);
    errs += test_i8_16(page, size);
    errs += test_i16_8(page, size);
    errs += test_i16_16(page, size);
    errs += test_i16_32(page, size);

    int p[8] = {1, 0, 0, 1, 1, 0, 1, 0}, t[8], xs[8], out[8];
    float ft[8], fout[8];
    for (int i = 0; i != 8; ++i)
        ft[i] = t[i] = i + 1, xs[i] = 100 + i;
    all_f32_8(p, ft, fout);
    errs += memcmp(ft, fout, sizeof(ft)) != 0;
    blend_i32_8(p, t, out);
    update_i32_8(p, t, xs);
    for (int i = 0; i != 8; ++i)
        errs += out[i] != (p[i] ? i + 1 : 7), errs += t[i] != (p[i] ? 100 + i : i + 1);
#endif
    return errs != 0;
}
