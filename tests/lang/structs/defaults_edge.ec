// Struct member defaults: composite defaults, constants, and scripts (spec 3.8.1).

struct Point {
    int x = 3, y = 4;
};

struct Box {
    Point p = { .x = 10 };       // its omitted members keep Point's defaults
    int sizes[3] = { 1, 2, 3 };
    Point q;                     // gets Point's defaults
};

const int SIZE = Box.sizes.len;  // not a constant, but fine at run time
int tbl[Point.x];                // a constant default is a constant expression

Box b;
print("%d %d %d %d", b.p.x, b.p.y, b.q.x, b.sizes[2]);   // expect: 10 4 3 3
print("%d %d", Box.p.x, Box.sizes[1]);                 // expect: 10 2
print("%d %d", SIZE, tbl.len);                         // expect: 3 3

// Defaults are copies: changing one instance leaves the default alone.
b.sizes[0] = 99;
Box c;
print("%d %d", c.sizes[0], Box.sizes[0]);              // expect: 1 1
