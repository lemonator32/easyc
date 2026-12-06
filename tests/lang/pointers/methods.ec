// Method calls: x.:m(args) is x.m(&x, args) and p->:m(args) is p->m(p, args).

typedef int (*GetFn)(const Counter *self, int add);
typedef void (*BumpFn)(Counter *self);

struct Counter {
    int n;
    GetFn get;
    BumpFn bump;
};

int counter_get(const Counter *self, int add) { return self->n + add; }
void counter_bump(Counter *self) { self->n++; }

int calls = 0;

Counter *pick(Counter *c) {
    calls++;
    return c;
}

int main() {
    Counter c = {.n = 10, .get = counter_get, .bump = counter_bump};
    print("%d", c.:get(5));
    // expect: 15
    c.:bump();
    c.:bump();
    print("%d", c.:get(0));
    // expect: 12

    Counter *p = &c;
    p->:bump();
    print("%d %d", p->:get(1), c.n);
    // expect: 14 13

    // the receiver is evaluated once
    print("%d", pick(p)->:get(0));
    // expect: 13
    print("%d", calls);
    // expect: 1

    Counter cs[2] = {c, c};
    int i = 0;
    cs[i++].:bump();
    print("%d %d %d", cs[0].n, cs[1].n, i);
    // expect: 14 13 1
    return 0;
}
