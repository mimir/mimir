typedef struct {
    long a, b, c;
} Big;

Big make_big(long);
long call_big(long);

Big c_big(long x) { return (Big){x, x + 1, x + 2}; }

int main(void) {
    Big b     = make_big(3);
    int fails = !(b.a == 3 && b.b == 4 && b.c == 9);
    fails |= (call_big(5) != 18) << 1;
    return fails;
}
