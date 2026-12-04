// Iterating while the map changes.

int main() {
    int m[int];
    for (int i = 0; i < 5; i++) m[i] = i;

    // Replacing values is allowed.
    for (int k : m) m[k] = m[k] * 10;
    int sum = 0;
    for (int k : m) sum += m[k];
    print("%d", sum);                       // expect: 100

    // break and continue
    for (int k : m) {
        if (k == 1) continue;
        if (k == 3) break;
        print("%d", k);
    }
    // expect: 0
    // expect: 2

    try {
        for (int k : m) m[k + 100] = 0;
    } catch (error e) {
        print("%s", e.message);             // expect: the map changed during the loop over it (keys were added or removed)
    }
    try {
        for (int k : m) map_remove(m, k);
    } catch (error e) {
        print("%d", m.len);                 // expect: 5
    }
    // Removing after the loop ends is fine.
    for (int k : m) { }
    map_remove(m, 0);
    print("%d", m.len);                     // expect: 5
    return 0;
}
