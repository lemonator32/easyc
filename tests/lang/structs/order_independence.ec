// Types and functions can be used before they are declared (spec 5).

int main() {
    Line l = make_line(1, 2, 3, 4);
    print("%d", length2(l));   // expect: 8
    return 0;
}

Line make_line(int x1, int y1, int x2, int y2) {
    return Line{ .a = Point{x1, y1}, .b = Point{x2, y2} };
}

int length2(Line l) {
    int dx = l.b.x - l.a.x;
    int dy = l.b.y - l.a.y;
    return dx * dx + dy * dy;
}

struct Line {
    Point a;
    Point b;
};

typedef Line Segment;

struct Point {
    int x;
    int y;
};
