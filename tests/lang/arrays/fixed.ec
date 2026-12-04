// Fixed-size arrays are values: copied on assignment and when passed.

struct Grid {
    int cells[9];
    string label;
};

int sum(int values[4]) {
    int total = 0;
    for (int v : values) { total += v; }
    values[0] = 1000;   // modifies the copy only
    return total;
}

int main() {
    int a[4] = {1, 2, 3, 4};
    print("%d %d", sum(a), a[0]);        // expect: 10 1

    int b[4] = a;
    b[1] = 20;
    print("%d %d", a[1], b[1]);          // expect: 2 20

    int sparse[5] = { [3] = 7, [1] = 2 };
    print("%d %d %d %d %d", sparse[0], sparse[1], sparse[2], sparse[3], sparse[4]);
    // expect: 0 2 0 7 0

    Grid g = { .label = "g" };
    for (int i = 0; i < g.cells.len; i++) { g.cells[i] = i * i; }
    Grid h = g;
    h.cells[8] = -1;
    print("%d %d %d", g.cells[8], h.cells[8], g.cells.len);   // expect: 64 -1 9

    Grid grids[3];
    grids[2].cells[4] = 44;
    grids[2].label = "third";
    int idx = 2;
    grids[idx].cells[idx + 2] += 1;
    print("%d %s", grids[2].cells[4], grids[idx].label);      // expect: 45 third

    double ds[3];
    ds[1] = 1.5;
    ds[1] *= 2;
    print("%g", ds[1]);                                       // expect: 3
    return 0;
}
