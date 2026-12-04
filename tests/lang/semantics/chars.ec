// char is a Unicode code point; arithmetic needs explicit casts.

bool is_lower(char c) {
    return c >= 'a' && c <= 'z';
}

char upper(char c) {
    if (!is_lower(c)) { return c; }
    return (char)((int)c - 32);
}

int main() {
    string s = "héllo, wörld";
    string out = "";
    for (char c : s) { out = out + to_string(upper(c)); }
    print("%s", out);                   // expect: HéLLO, WöRLD
    char e = '€';
    print("%d %c", (int)e, e);          // expect: 8364 €
    print("%s", '\u{1F600}' > 'z');     // expect: true
    return 0;
}
