// if / else chains, logical operators and short-circuit evaluation.

int calls = 0;

bool touch(bool v) {
    calls++;
    return v;
}

string classify(int n) {
    if (n < 0) {
        return "negative";
    } else if (n == 0) {
        return "zero";
    } else if (n < 10) {
        return "small";
    }
    return "large";
}

int main() {
    print("%s %s %s %s", classify(-3), classify(0), classify(7), classify(99));
    // expect: negative zero small large
    if (touch(false) && touch(true)) { print("no"); }
    if (touch(true) || touch(true)) { print("yes"); }   // expect: yes
    print("%d", calls);                                  // expect: 2
    bool t = true;
    print("%s %s %s", !t, t && !t, t || !t);             // expect: false false true
    int x = 5;
    int y = x > 3 ? 100 : 200;
    print("%d", y);                                      // expect: 100
    print("%s", x % 2 == 0 ? "even" : "odd");            // expect: odd
    return 0;
}
