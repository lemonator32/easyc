// Composite values that read themselves while being assigned.

struct Point {
    int x;
    int y;
};

struct Pair {
    Point a;
    Point b;
};

int main() {
    Point p = {1, 2};
    p = Point{ .x = p.y, .y = p.x };   // swap: the right side is built before the store
    print("%d %d", p.x, p.y);          // expect: 2 1

    Pair q = { .a = {1, 1}, .b = {2, 2} };
    q = Pair{ .a = q.b, .b = q.a };
    print("%d %d", q.a.x, q.b.x);      // expect: 2 1

    q.a = q.b;
    q.b.x = 9;
    print("%d %d", q.a.x, q.b.x);      // expect: 1 9

    int arr[3] = {1, 2, 3};
    arr = {arr[2], arr[1], arr[0]};
    print("%d %d %d", arr[0], arr[1], arr[2]);   // expect: 3 2 1

    Point pts[..] = { Point{1, 1}, Point{2, 2} };
    pts[0] = pts[1];
    pts[1].x = 7;
    print("%d %d", pts[0].x, pts[1].x);   // expect: 2 7

    bool flag = true;
    Point chosen = flag ? Point{5, 6} : p;
    print("%d %d", chosen.x, chosen.y);   // expect: 5 6
    return 0;
}
