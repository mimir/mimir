void exit(int);

static int clobber(volatile char* a) {
    for (int i = 0; i != 64; ++i)
        a[i] = 77;
    return a[5];
}

void step(int* p) { ++*p; }

void noise(void) {
    volatile char a[64];
    clobber(a);
}

void finish(int* p) {
    volatile char a[64];
    int x = clobber(a);
    exit(*p + x - 77);
}
