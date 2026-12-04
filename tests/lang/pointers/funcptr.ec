// Function pointers.

typedef int (*BinOp)(int, int);
typedef void (*Visit)(int *x);

int add(int a, int b) { return a + b; }
int mul(int a, int b) { return a * b; }
void twice(int *x) { *x *= 2; }

int fold(const int xs[], int start, BinOp op) {
    int acc = start;
    for (int x : xs) acc = op(acc, x);
    return acc;
}

struct Handler {
    string name;
    BinOp op;
};

int main() {
    int xs[] = {1, 2, 3, 4};
    print("%d %d", fold(xs, 0, add), fold(xs, 1, mul));
    // expect: 10 24

    Handler hs[2] = {{"add", add}, {"mul", mul}};
    for (Handler h : hs) print("%s: %d", h.name, h.op(6, 7));
    // expect: add: 13
    // expect: mul: 42

    BinOp f = NULL;
    print("%d", (int)(f == NULL));
    // expect: 1
    f = mul;
    print("%d %d", (int)(f == mul), (int)(f != add));
    // expect: 1 1

    Visit v = twice;
    int n = 21;
    v(&n);
    print("%d", n);
    // expect: 42
    return 0;
}
