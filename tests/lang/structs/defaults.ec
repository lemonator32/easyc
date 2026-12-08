// Struct member default values and members written with a body (spec 3.8.1).

int counter = 10;
int next_id() { counter++; return counter; }

struct Foobar {
    int a = 0;
    int add(const Foobar *self, int b) {
        return self->a + b;
    }
    int (*sub)(const Foobar *self, int b);
};

int Foobar_sub(const Foobar *self, int b) { return self->a - b; }

struct Point {
    int x = 3, y = 4;
    string label = "origin";
    double scale = 1.5;
};

struct Holder {
    Point p;
    Point ps[2];
    int id = next_id();          // runs once, in the file's top-level code
};

struct WithFn {
    int (*op)(const Foobar *self, int b) = Foobar_sub;
};

Foobar foobar;
print("%d", foobar.a);                       // expect: 0
print("%d", foobar.:add(5));                 // expect: 5
foobar.a = 7;
print("%d", foobar.:add(1));                 // expect: 8
print("%s", to_string(foobar.sub == NULL));             // expect: true

// Type.member is the default itself, usable as a function.
print("%d", Foobar.add(&foobar, 2));         // expect: 9
print("%s", to_string(foobar.add == Foobar.add));       // expect: true

// A member can be replaced per instance and restored from the default.
foobar.add = Foobar_sub;
print("%d", foobar.:add(1));                 // expect: 6
foobar.add = Foobar.add;
print("%d", foobar.:add(1));                 // expect: 8

// Designated initializers override; omitted members keep their defaults.
Foobar f2 = { .a = 4 };
print("%d", f2.:add(1));                     // expect: 5
Point q = { .y = 9 };
print("%d %d %s %g", q.x, q.y, q.label, q.scale);   // expect: 3 9 origin 1.5
print("%d %s", Point.x, Point.label);        // expect: 3 origin

// Nested structs, arrays, heap objects and dynamic arrays use defaults too.
Holder h;
print("%d %d %d", h.p.x, h.ps[1].y, h.id);   // expect: 3 4 11
Holder h2;
print("%d", h2.id);                          // expect: 11
Point *pp = new Point;
print("%d", pp->y);                          // expect: 4
Point pts[..];
array_push(pts, Point{ .x = 1 });
print("%d %d", pts[0].x, pts[0].y);          // expect: 1 4
Point arr[] = new Point[3];
print("%d", arr[2].x);                       // expect: 3

WithFn w;
print("%d", w.op(&foobar, 3));               // expect: 4

int main() {
    Foobar local;
    print("%d", local.:add(10));             // expect: 10
    Point p;
    print("%d", p.x + p.y);                  // expect: 7
    return 0;
}
