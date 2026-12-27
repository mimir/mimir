static int calls;

int c_save(void* k) { return k ? calls++ % 3 : -1; }

int f(int, int);
int g(int, int);

int main(void) {
    if (f(3, 5) != 58) return 1;
    if (f(2, 4) != 52) return 2;
    if (g(3, 5) != 55) return 3;
    return 0;
}
