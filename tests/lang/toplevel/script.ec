// Top-level code: a file without main is a script. Its statements run in
// order with the global initializers, when the file is first loaded.

struct Pair {
    int x;
    int y;
};

Pair pair = { .x = 1, .y = 2 };
print("(%d, %d)", pair.x, pair.y);              // expect: (1, 2)

pair.x += 10;
swap(&pair);
print("(%d, %d)", pair.x, pair.y);              // expect: (2, 11)

void swap(Pair *p) {
    int t = p->x;
    p->x = p->y;
    p->y = t;
}

// Globals declared after a statement are initialized when reached.
int total = 0;
for (int i = 1; i <= 4; i++) {
    total += i;
}
print("%d", total);                             // expect: 10

// Locals of blocks and loops stay local; a defer runs at the end of its block.
{
    defer print("block done");
    int total = -1;
    print("%d", total);                         // expect: -1
}                                               // expect: block done
print("%d", total);                             // expect: 10

// Functions can use globals declared anywhere, but one that runs before a
// global's declaration is reached sees its zero value.
print("%s", describe());                        // expect: total=10 label=
string label = "late";
print("%s", describe());                        // expect: total=10 label=late

string describe() {
    return format("total=%d label=%s", total, label);
}

// Expressions, compound literals, control flow and errors.
Pair{ .x = 5 };
if (total > 5) print("big");                    // expect: big
else print("small");

int squares[..];
int base[3] = { 1, 2, 3 };
for (int n : base) array_push(squares, n * n);
print("%d %d", squares.len, squares[2]);        // expect: 3 9

try {
    throw error{"boom", 1};
} catch (error e) {
    print("caught %s", e.message);              // expect: caught boom
}

outer: while (true) {
    while (true) break outer;
}

switch (total) {
case 10:
    print("ten");                               // expect: ten
    break;
default:
    break;
}

// A compile-time constant may be used before its declaration.
print("%d", LIMIT);                             // expect: 99
const int LIMIT = 99;
