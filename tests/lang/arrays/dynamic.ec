// Dynamic arrays: growable reference types and their built-in functions.

struct Item {
    string name;
    int qty;
};

void fill(int xs[..], int n) {
    for (int i = 0; i < n; i++) { array_push(xs, i); }
}

string join(int xs[..]) {
    string s = "";
    for (int x : xs) { s = s + to_string(x) + ","; }
    return s;
}

int main() {
    int xs[..];
    print("%d", xs.len);              // expect: 0
    fill(xs, 5);                      // reference semantics: xs sees the pushes
    print("%s", join(xs));            // expect: 0,1,2,3,4,

    int ys[..] = xs;                  // ys aliases xs
    array_push(ys, 99);
    print("%d %d", xs.len, xs[5]);    // expect: 6 99

    int last = array_pop(xs);
    print("%d %d", last, xs.len);     // expect: 99 5

    array_insert(xs, 0, -1);
    array_insert(xs, xs.len, 50);
    array_remove(xs, 3);
    print("%s", join(xs));            // expect: -1,0,1,3,4,50,

    xs[1] = 7;
    xs[2] += 10;
    xs[3]++;
    print("%s", join(xs));            // expect: -1,7,11,4,4,50,

    array_clear(xs);
    print("%d", ys.len);              // expect: 0

    Item items[..] = { Item{"apple", 3}, { .name = "pear", .qty = 1 } };
    array_push(items, Item{ .name = "fig", .qty = 12 });
    items[1].qty += 4;
    int total = 0;
    for (Item it : items) { total += it.qty; }
    print("%d %s %s", total, items[1].name, items[2].name);   // expect: 20 pear fig

    Item popped = array_pop(items);
    print("%s %d", popped.name, items.len);                   // expect: fig 2

    int big[..];
    for (int i = 0; i < 10000; i++) { array_push(big, i); }
    long s = 0;
    for (int v : big) { s += v; }
    print("%d", s);                                           // expect: 49995000
    return 0;
}
