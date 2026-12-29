typedef struct {
    long long a, b, c;
} Big;
typedef struct {
    Big (*f)(long long);
    long long x;
} Pair;

Pair make(long long);

int main(void) {
    Pair p = make(4);
    Big b  = p.f(p.x);
    return b.a == 4 && b.b == 5 && b.c == 6 ? 0 : 1;
}
