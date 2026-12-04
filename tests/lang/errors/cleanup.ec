// Misuse of defer, try, throw and goto.

int f() {
    defer {
        return 1;            // error: 5:9 cannot return from inside a defer
    }
    return 0;
}

void g(int k) {
    switch (k) {
    case 1:
        defer print("x");    // error: 13:9 defer must be a statement directly inside a { } block (wrap the case body in braces)
        break;
    default:
        break;
    }
    for (int i = 0; i < 3; i++) {
        defer {
            break;           // error: 20:13 cannot break out of a defer
        }
    }
    try {
    } catch (int e) {        // error: 24:14 catch must declare an 'error' variable, e.g. catch (error e), not 'int'
    }
    throw "oops";            // error: 26:11 cannot convert 'string' to 'error' in throw statement
    goto nowhere;            // error: 27:10 no label 'nowhere' in this function
    goto inner;              // error: 28:5 goto 'inner' jumps into a block (it may only jump to labels in the same or an enclosing block)
    {
    inner:
        print("in");
    }
    goto later;              // error: 33:5 goto 'later' jumps over the declaration of 'y'
    int y = 1;
later:
    print("%d", y);
dup:
    print("a");
dup:                         // error: 39:1 duplicate label 'dup'
    return;
}

int main() {
    return f();
}
