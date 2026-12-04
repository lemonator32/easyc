// Looking items up by name with linear search over an array of structs, as
// scripts did before maps. Compare with map.ec.
struct Item { string name; int stock; };

int find(const Item items[], string name) {
    for (int i = 0; i < items.len; i++) {
        if (items[i].name == name) return i;
    }
    return -1;
}

int main() {
    Item items[..];
    for (int i = 0; i < 500; i++) array_push(items, Item{ .name = format("item-%d", i), .stock = i });
    string queries[..];
    for (int i = 0; i < 1000; i++) array_push(queries, format("item-%d", (i * 37) % 600));
    long total = 0;
    int misses = 0;
    for (int round = 0; round < 200; round++) {
        for (string q : queries) {
            int at = find(items, q);
            if (at < 0) misses++;
            else total += items[at].stock;
        }
    }
    print("%d %d", total, misses);
    return 0;
}

// output: 41558400 33000
