// import brings a file's exports into this file's top-level scope.
import "_lib/geo";

int apply(Op f, int v) {
    return f(v);
}

int main() {
    Point a = { .x = 1, .y = 2 };
    Point b = Point{ .x = 4, .y = 6 };
    print("%d", geo_dist2(a, b));                 // expect: 25
    print("%d %d", geo_calls, GEO_ORIGIN);        // expect: 1 0

    // Imported type names parse as types in declarations.
    Point *p = &a;
    p->x = 10;
    print("%d", a.x);                             // expect: 10

    Point moved = geo_move(a, SOUTH);
    print("%d %d", moved.x, moved.y);             // expect: 10 1
    Dir d = WEST;
    print("%s", d == WEST ? "west" : "other");    // expect: west

    // Function pointers to imported functions, through an imported typedef.
    Op f = geo_twice;
    print("%d %d", f(4), apply(geo_twice, 21));   // expect: 8 42

    // Imported globals can be assigned and pointed to.
    geo_calls = 40;
    int *c = &geo_calls;
    *c += 2;
    print("%d", geo_calls);                       // expect: 42

    Point *h = new Point{ .x = 7 };
    print("%d %d", h->x, h->y);                   // expect: 7 0
    return 0;
}
