// try/catch/throw, runtime errors as values, and defers during unwinding.

string trail;

void step(string s) {
    trail = trail + s;
}

void fail(string msg, int code) {
    defer step("f");
    throw error{msg, code};
}

int divide(int a, int b) {
    return a / b;
}

void nested() {
    defer step("1");
    {
        defer step("2");
        fail("deep", 7);
        step("x");
    }
    step("y");
}

int main() {
    try {
        fail("bad input", 42);
        print("not reached");
    } catch (error e) {
        print("caught '%s' code %d", e.message, e.code);
    }
    // expect: caught 'bad input' code 42

    try {
        print("%d", divide(1, 0));
    } catch (error e) {
        print("runtime: %s (%d)", e.message, e.code);
    }
    // expect: runtime: division by zero (-1)

    trail = "";
    try {
        nested();
    } catch (error e) {
        step("c");
    }
    print("%s", trail);                 // expect: f21c

    // Rethrowing keeps the original message.
    try {
        try {
            int xs[3];
            int i = 5;
            xs[i] = 1;
        } catch (error inner) {
            throw inner;
        }
    } catch (error outer) {
        print("outer: %s", outer.message);
    }
    // expect: outer: index 5 is out of range for an array of length 3

    // An error in a defer replaces the one being propagated.
    try {
        defer fail("from defer", 2);
        fail("first", 1);
    } catch (error e) {
        print("%s %d", e.message, e.code);
    }
    // expect: from defer 2

    // The trace names the functions the error passed through.
    try {
        nested();
    } catch (error e) {
        print("%d", (int)string_contains(e.trace, "at nested"));
    }
    // expect: 1

    int tries = 0;
    for (int i = 0; i < 3; i++) {
        try {
            tries++;
            if (i < 2) throw error{"again", i};
            break;
        } catch (error e) {
            continue;
        }
    }
    print("tries %d", tries);           // expect: tries 3
    return 0;
}
