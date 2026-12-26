int foo(int);
int c_step(int x) { return x + 1; }
int main() { return foo(17) == 12 * (17 + 18 + 19) + 3 + 1 ? 0 : 1; }
