// String library functions, parsing and StringBuilder.

int main() {
    string s = "  Hello, World  ";
    string t = string_trim(s);
    print("[%s]", t);                                         // expect: [Hello, World]
    print("%d %d", string_find(t, "World"), string_find(t, "xyz")); // expect: 7 -1
    print("%d %d %d", (int)string_contains(t, "lo, W"),
          (int)string_starts_with(t, "Hell"), (int)string_ends_with(t, "d!")); // expect: 1 1 0
    print("%s %s", string_to_upper("abc"), string_to_lower("DeF"));  // expect: ABC def
    print("%s", string_replace("a-b-c", "-", "+"));          // expect: a+b+c
    print("%s", string_repeat("ab", 3));                      // expect: ababab
    print("%d %d", string_compare("a", "b"), string_compare("b", "a")); // expect: -1 1

    string parts[..] = string_split("x,y,,z", ",");
    print("%d [%s] [%s]", parts.len, parts[0], parts[2]);    // expect: 4 [x] []
    print("%s", string_join(parts, "|"));                    // expect: x|y||z

    int n = 0;
    double d = 0.0;
    bool ok = parse_int("-123", &n);
    print("%d %d", (int)ok, n);                               // expect: 1 -123
    ok = parse_int("12x", &n);
    print("%d %d", (int)ok, n);                               // expect: 0 -123
    ok = parse_double("2.5e3", &d);
    print("%d %g", (int)ok, d);                               // expect: 1 2500

    print("%s", format("%d-%s-%.1f", 7, "x", 0.25));          // expect: 7-x-0.2

    StringBuilder sb;
    sb_append(&sb, "abc");
    sb_append_char(&sb, '!');
    sb_appendf(&sb, " %d+%d=%d", 2, 2, 4);
    print("%d [%s]", sb_len(&sb), sb_to_string(&sb));         // expect: 10 [abc! 2+2=4]
    sb_clear(&sb);
    sb_append(&sb, "again");
    print("%s", sb_to_string(&sb));                           // expect: again
    return 0;
}
