struct Pair {
    int x;
    int y;
};

Pair pair = { .x = 0, .y = 0 };
print("(%d, %d)", pair.x, pair.y);
pair = Pair{ .x = 3, .y = 4 };
print("(%d, %d)", pair.x, pair.y);
