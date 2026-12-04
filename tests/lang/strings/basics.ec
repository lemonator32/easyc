// Strings: concatenation, comparison, length, indexing, slicing, iteration.

int main() {
    string a = "Hello";
    string b = a + ", " + "world";
    print("%s %d", b, b.len);                      // expect: Hello, world 12
    print("%s %s %s", a == "Hello", a != "hello", "abc" < "abd");   // expect: true true true
    print("%d %d", a[0], a[4]);                    // expect: 72 111
    print("[%s] [%s] [%s] [%s]", b[0:5], b[7:], b[:2], b[3:3]);   // expect: [Hello] [world] [He] []
    string s = "";
    s += "x";
    s += "y";
    print("%s", s);                                // expect: xy
    string empty;
    print("[%s] %d %s", empty, empty.len, empty == "");   // expect: [] 0 true

    string word = "naïve 日本";
    int chars = 0;
    for (char c : word) { chars++; }
    print("%d %d", word.len, chars);               // expect: 13 8

    string esc = "tab\there\nquote\" \\ \x41 \u{1F600}";
    print("%s", esc);
    // expect: tab	here
    // expect: quote" \ A 😀
    string joined = "con" "cat" "enated";
    print("%s", joined);                           // expect: concatenated
    print("%s", "" + "" == "");                    // expect: true
    return 0;
}
