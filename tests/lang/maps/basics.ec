// Maps: insert, replace, look up, remove, and the order of keys.

typedef int Counts[string];

Counts count_words(const string words[]) {
    Counts c;
    for (string w : words) {
        if (!map_has(c, w)) c[w] = 0;
        c[w]++;
    }
    return c;
}

void add(int m[string], string k, int v) {
    m[k] = v;
}

int main() {
    int ages[string];
    print("%d", ages.len);                    // expect: 0
    ages["bob"] = 42;
    ages["ann"] = 7;
    ages["bob"] = 43;                         // replacing keeps the position
    print("%d %d %d", ages["bob"], ages["ann"], ages.len); // expect: 43 7 2
    for (string k : ages) print("%s", k);     // expect: bob
                                              // expect: ann

    // Removing and inserting again moves a key to the end.
    print("%s", to_string(map_remove(ages, "bob")));  // expect: true
    print("%s", to_string(map_remove(ages, "bob")));  // expect: false
    ages["cy"] = 1;
    ages["bob"] = 2;
    for (string k : ages) print("%s=%d", k, ages[k]);
    // expect: ann=7
    // expect: cy=1
    // expect: bob=2

    int v = -1;
    print("%s %d", to_string(map_get(ages, "cy", &v)), v);    // expect: true 1
    print("%s %d", to_string(map_get(ages, "zz", &v)), v);    // expect: false 1

    // A map is shared when it is assigned or passed.
    int alias[string] = ages;
    add(alias, "dee", 4);
    print("%d %d", ages.len, ages["dee"]);    // expect: 4 4

    map_clear(ages);
    print("%d %d", ages.len, alias.len);      // expect: 0 0
    ages["after"] = 1;
    for (string k : ages) print("%s", k);     // expect: after

    Counts c = count_words({"a", "b", "a", "c", "a", "b"});
    for (string w : c) print("%s %d", w, c[w]);
    // expect: a 3
    // expect: b 2
    // expect: c 1

    // Compound assignment and ++ on entries.
    c["a"] *= 10;
    c["c"]--;
    print("%d %d", c["a"], c["c"]);           // expect: 30 0
    return 0;
}
