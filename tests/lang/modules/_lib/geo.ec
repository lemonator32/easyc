// Imported by the module tests: exports types, constants, globals and functions.

export struct Point {
    int x;
    int y;
};

export enum Dir { NORTH, EAST, SOUTH, WEST };

export typedef int (*Op)(int);

export const int GEO_ORIGIN = 0;

export int geo_calls = 0;

// Private: files that import this one cannot see it.
int helper(int v) {
    return v * 2;
}

export int geo_dist2(Point a, Point b) {
    geo_calls++;
    int dx = a.x - b.x;
    int dy = a.y - b.y;
    return dx * dx + dy * dy;
}

export int geo_twice(int v) {
    return helper(v);
}

export Point geo_move(Point p, Dir d) {
    switch (d) {
    case NORTH: p.y++; break;
    case EAST: p.x++; break;
    case SOUTH: p.y--; break;
    case WEST: p.x--; break;
    }
    return p;
}

// An imported file's main never runs.
int main() {
    print("geo main must not run");
    return 1;
}
