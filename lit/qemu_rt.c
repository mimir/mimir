// The freestanding runtime against which `--param qemu=arm` links the native legs of lit for `qemu-aarch64`.
// It needs no AArch64 sysroot: `_start`, `exit`, and the few libc functions that the tests call.

typedef unsigned long size_t;

int main(int, char**);

static long syscall1(long n, long a) {
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8) : "memory");
    return x0;
}

void exit(int status) { syscall1(93, status); }

void start(long* sp) { exit(main((int)sp[0], (char**)(sp + 1))); }

__asm__(".globl _start\n_start:\n\tmov x0, sp\n\tbl start\n");

size_t strlen(const char* s) {
    size_t n = 0;
    while (s[n])
        ++n;
    return n;
}

int atoi(const char* s) {
    int sign = 1, n = 0;
    if (*s == '-') sign = -1, ++s;
    while (*s >= '0' && *s <= '9')
        n = 10 * n + (*s++ - '0');
    return sign * n;
}

long long llabs(long long n) { return n < 0 ? -n : n; }

// A bump allocator: the tests are short-lived.
static char heap[1 << 26] __attribute__((aligned(16)));
static size_t top;

void* malloc(size_t n) {
    void* p = heap + top;
    top += (n + 15) & ~(size_t)15;
    return p;
}

void free(void* p) { (void)p; }

void* memcpy(void* dst, const void* src, size_t n) {
    char* d       = dst;
    const char* s = src;
    while (n--)
        *d++ = *s++;
    return dst;
}

void* memset(void* dst, int c, size_t n) {
    char* d = dst;
    while (n--)
        *d++ = (char)c;
    return dst;
}
