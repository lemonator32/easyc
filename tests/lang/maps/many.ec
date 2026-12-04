// Many keys, many removals, and keys that look alike: lookups stay correct
// and fast (the test would time out if probing were not bounded).

struct Thing { string label; int *value; };

int main() {
    long m[long];
    for (long i = 0; i < 100000; i++) m[i << 32] = i;
    for (long i = 0; i < 100000; i += 2) map_remove(m, i << 32);
    long sum = 0;
    for (long k : m) sum += m[k];
    print("%d %d", m.len, sum);                     // expect: 50000 2500000000

    Thing things[string];
    string prefix = string_repeat("x", 200);
    for (int round = 0; round < 20; round++) {
        for (int i = 0; i < 1000; i++) {
            int *p = new int;
            *p = i;
            things[prefix + to_string(i)] = Thing{ .label = to_string(i), .value = p };
        }
        for (int i = 0; i < 1000; i += 3) map_remove(things, prefix + to_string(i));
    }
    int total = 0;
    for (string k : things) total += *things[k].value;
    print("%d %s", things.len, things[prefix + "998"].label); // expect: 666 998
    print("%d", total);                             // expect: 332667
    return 0;
}
