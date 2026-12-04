// Every kind of key.

enum Color { RED = 5, GREEN = -1, BLUE };

int main() {
    string by_byte[byte];
    by_byte[255] = "max";
    by_byte[0] = "zero";
    print("%s %s", by_byte[255], by_byte[0]);     // expect: max zero

    int by_long[long];
    by_long[-9000000000] = 1;
    by_long[9000000000] = 2;
    print("%d %d", by_long[-9000000000], by_long[9000000000]); // expect: 1 2

    int by_ulong[ulong];
    by_ulong[18446744073709551615] = 3;
    print("%d", by_ulong[18446744073709551615]); // expect: 3

    int by_short[int16];
    by_short[-1] = 4;
    print("%d %s", by_short[-1], to_string(map_has(by_short, 1))); // expect: 4 false

    int by_char[char];
    by_char['é'] = 5;
    by_char['a'] = 6;
    print("%d %d", by_char['é'], by_char['a']);   // expect: 5 6

    string by_bool[bool];
    by_bool[true] = "yes";
    by_bool[false] = "no";
    print("%s %s %d", by_bool[true], by_bool[false], by_bool.len); // expect: yes no 2

    string names[Color];
    names[BLUE] = "blue";
    names[GREEN] = "green";
    for (Color k : names) print("%d %s", (int)k, names[k]);
    // expect: 0 blue
    // expect: -1 green

    int by_bytes[Bytes];
    by_bytes[string_to_bytes("ab")] = 7;
    by_bytes[string_to_bytes("")] = 8;
    print("%d %d", by_bytes[string_to_bytes("ab")], by_bytes[string_to_bytes("")]); // expect: 7 8

    // Strings are compared by content, not identity.
    int s[string];
    string k = "ke";
    s[k + "y"] = 9;
    print("%d", s["key"]);                         // expect: 9

    // A loop variable of a wider type than the key.
    long total = 0;
    int small[byte];
    small[200] = 1;
    small[100] = 1;
    for (long b : small) total += b;
    print("%d", total);                            // expect: 300
    return 0;
}
