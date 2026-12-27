void exit(int);

int step(int x) { return x + 1; }
void quit(int x) { exit(x & 0xff ^ 0x55); }
void nop(void) {}
