// Pointers to locals, globals, struct members, array elements and new objects.

struct Point {
    int x;
    int y;
};

struct Node {
    int value;
    Node *next;
};

int counter;

void bump(int *p) {
    *p = *p + 1;
}

void move_by(Point *p, int dx) {
    p->x += dx;
    p->y++;
}

int *pick(int *a, int *b, bool first) {
    if (first) return a;
    return b;
}

// A pointer to a local stays valid after the function returns.
int *make_counter() {
    int c = 40;
    return &c;
}

int sum_list(const Node *n) {
    int s = 0;
    while (n != NULL) {
        s += n->value;
        n = n->next;
    }
    return s;
}

int main() {
    int a = 1;
    int *p = &a;
    bump(p);
    bump(&a);
    print("a = %d", a);
    // expect: a = 3

    bump(&counter);
    print("counter = %d", counter);
    // expect: counter = 1

    Point pt = {1, 2};
    move_by(&pt, 10);
    int *py = &pt.y;
    *py *= 10;
    print("pt = %d %d", pt.x, pt.y);
    // expect: pt = 11 30

    int arr[3] = {5, 6, 7};
    int *e = &arr[1];
    *e = 60;
    print("arr = %d %d %d", arr[0], arr[1], arr[2]);
    // expect: arr = 5 60 7

    int b = 100;
    *pick(&a, &b, false) = 200;
    print("b = %d", b);
    // expect: b = 200

    int *c = make_counter();
    *c += 2;
    print("c = %d", *c);
    // expect: c = 42

    Node *head = NULL;
    for (int i = 1; i <= 4; i++) {
        Node *n = new Node;
        n->value = i;
        n->next = head;
        head = n;
    }
    print("sum = %d", sum_list(head));
    // expect: sum = 10

    Point *q = new Point{.y = 9};
    print("q = %d %d", q->x, q->y);
    // expect: q = 0 9
    Point copy = *q;
    q->x = 5;
    print("copy = %d %d, q = %d", copy.x, copy.y, (*q).x);
    // expect: copy = 0 9, q = 5

    int *n1 = NULL;
    print("%d %d %d", (int)(n1 == NULL), (int)(p == &a), (int)(p != NULL));
    // expect: 1 1 1
    return 0;
}
