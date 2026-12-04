// defer runs at the end of its block, last in first out, on every exit path.

int log_n;
string log_s;

void note(string s) {
    log_s = log_s + s;
}

int early(bool quit) {
    defer note("a");
    {
        defer note("b");
        if (quit) return 1;
        note("c");
    }
    note("d");
    return 2;
}

int loop() {
    int n = 0;
    for (int i = 0; i < 4; i++) {
        defer note(to_string(i));
        if (i == 1) continue;
        if (i == 3) break;
        n++;
    }
    return n;
}

int value_before_defer() {
    int x = 1;
    defer x = 100;
    return x;            // the value is computed before the defer runs
}

int main() {
    {
        defer print("three");
        defer print("two");
        print("one");
    }
    // expect: one
    // expect: two
    // expect: three

    log_s = "";
    int r = early(true);
    print("%d %s", r, log_s);           // expect: 1 ba
    log_s = "";
    r = early(false);
    print("%d %s", r, log_s);           // expect: 2 cbda

    log_s = "";
    r = loop();
    print("%d %s", r, log_s);           // expect: 2 0123

    print("%d", value_before_defer());  // expect: 1

    int depth = 0;
    defer print("main done %d", depth);
    depth = 5;
    return 0;
}
// expect: main done 5
