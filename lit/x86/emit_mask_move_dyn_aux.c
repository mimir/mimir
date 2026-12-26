#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

void wrap(const int*, const int*, long long, int*);
void zipped(const int*, const int*, long long, int*);
void narrow(const int*, int*, int, const int*);
void narrow_wrap(const int*, const int*, int, int*);
void inc_all(int*, int);

int main() {
    long size  = sysconf(_SC_PAGESIZE);
    char* page = mmap(0, 3 * size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED || mprotect(page, size, PROT_NONE) || mprotect(page + 2 * size, size, PROT_NONE)) return 2;
    int* begin = (int*)(page + size);
    int* end   = (int*)(page + 2 * size);
    int errs   = 0;

    // The first or last k lanes lie in the page.
    for (int k = 0; k <= 8; ++k)
        for (int front = 0; front != 2; ++front) {
            int p[8], xs[8], out[4][8];
            int* t = front ? end - k : begin - (8 - k);
            for (int j = 0; j != 8; ++j) {
                p[j]  = (front ? j < k : j >= 8 - k) && j % 3 != 1;
                xs[j] = 100 + j;
                if (front ? j < k : j >= 8 - k) t[j] = j + 1;
            }
            // `begin` is the array, so i is negative if the last k lanes are in the page.
            wrap(p, begin, t - begin, out[0]);
            zipped(p, begin, t - begin, out[1]);
            wrap(p, t - 5, 5, out[2]);
            narrow_wrap(p, t - 5, 5, out[3]);
            for (int j = 0; j != 8; ++j)
                for (int o = 0; o != 4; ++o)
                    errs += out[o][j] != (p[j] ? j + 1 : 7);
            narrow(p, t - 5, 5, xs);
            for (int j = 0; j != 8; ++j)
                if (front ? j < k : j >= 8 - k) errs += t[j] != (p[j] ? 100 + j : j + 1);
        }

    for (int n = 0; n != 30; ++n) {
        int* t = end - n;
        for (int i = 0; i != n; ++i)
            t[i] = i;
        inc_all(t, n);
        for (int i = 0; i != n; ++i)
            errs += t[i] != i + 1;
    }

    if (errs) printf("%d errors\n", errs);
    return errs != 0;
}
