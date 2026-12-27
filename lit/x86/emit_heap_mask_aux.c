typedef unsigned char u8;

void blend16(u8*, u8*, u8*);
void blend64(u8*, u8*, u8*);

static int check(void (*blend)(u8*, u8*, u8*), int n) {
    u8 a[64], b[64], c[64], expected[64];
    for (int i = 0; i < n; ++i) {
        a[i]        = i * 37;
        b[i]        = i * 91 + 5;
        c[i]        = i ^ 85;
        expected[i] = a[i] > b[i] ? a[i] : c[i];
    }
    blend(a, b, c);
    for (int i = 0; i < n; ++i)
        if (b[i] != expected[i]) return 1;
    return 0;
}

int main(void) { return check(blend16, 16) + 2 * check(blend64, 64); }
