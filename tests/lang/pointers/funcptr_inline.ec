// Function pointer struct members and parameters written inline, without a
// typedef.

typedef int (*BinOp)(int, int);

struct Foobar {
    int a;
    int (*add)(const Foobar *self, int b);
    void (*reset)(Foobar *self), (*bump)(Foobar *);
    int (*pick)(void);
};

int foobar_add(const Foobar *self, int b) { return self->a + b; }
void foobar_reset(Foobar *self) { self->a = 0; }
void foobar_bump(Foobar *self) { self->a++; }
int seven() { return 7; }
int sub(int a, int b) { return a - b; }

struct Ops {
    int (*op)(int, int);
};

int fold(const int xs[], int start, int (*op)(int acc, int x)) {
    int acc = start;
    for (int x : xs) acc = op(acc, x);
    return acc;
}

void each(int xs[], void (*visit)(int *), int times) {
    for (int i = 0; i < times; i++)
        for (int j = 0; j < xs.len; j++) visit(&xs[j]);
}

void dbl(int *x) { *x *= 2; }

// An inline parameter accepts a typedef'd value, and passes it on.
int apply(BinOp f, int a, int b) { return f(a, b); }
int relay(int (*g)(int, int), int a, int b) { return apply(g, a, b); }

int main() {
    Foobar f = {40, foobar_add, foobar_reset, foobar_bump, seven};
    print("%d", f.add(&f, 2));
    // expect: 42
    print("%d", f.:add(3));
    // expect: 43
    Foobar *p = &f;
    p->:bump();
    print("%d %d", f.a, p->pick());
    // expect: 41 7
    p->:reset();
    print("%d", f.a);
    // expect: 0

    // An inline member has the same type as the equivalent typedef.
    BinOp b = sub;
    Ops o = {b};
    BinOp back = o.op;
    print("%d %d", o.op(9, 4), (int)(back == sub));
    // expect: 5 1

    int xs[] = {1, 2, 3, 4};
    print("%d %d", fold(xs, 0, sub), relay(b, 10, 3));
    // expect: -10 7
    each(xs, dbl, 2);
    print("%d %d", xs[0], xs[3]);
    // expect: 4 16
    return 0;
}
