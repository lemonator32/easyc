// The same lookups as linear.ec, through a map from name to item.
struct Item { string name; int stock; };

int main() {
    Item items[string];
    for (int i = 0; i < 500; i++) {
        string name = format("item-%d", i);
        items[name] = Item{ .name = name, .stock = i };
    }
    string queries[..];
    for (int i = 0; i < 1000; i++) array_push(queries, format("item-%d", (i * 37) % 600));
    long total = 0;
    int misses = 0;
    Item it;
    for (int round = 0; round < 200; round++) {
        for (string q : queries) {
            if (map_get(items, q, &it)) total += it.stock;
            else misses++;
        }
    }
    print("%d %d", total, misses);
    return 0;
}

// output: 41558400 33000
