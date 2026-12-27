struct Op {
    _Bool tag;
    void* val;
};

struct Op make(void);
int entry(struct Op);

int main(void) { return entry(make()) == 3 && entry((struct Op){1, (void*)42}) == 42 ? 0 : 1; }
