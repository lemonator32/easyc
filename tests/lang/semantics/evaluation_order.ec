// Operands and arguments are evaluated left to right (spec 6).

string log = "";

int note(int v) {
    log = log + to_string(v);
    return v;
}

int three(int a, int b, int c) {
    return a * 100 + b * 10 + c;
}

int main() {
    int r = note(1) + note(2) * note(3);
    print("%d %s", r, log);            // expect: 7 123
    log = "";
    print("%d %s", three(note(4), note(5), note(6)), log);   // expect: 456 456

    int a = 1;
    int b = a + (a = 5);               // the left operand is read before the assignment
    print("%d %d", a, b);              // expect: 5 6

    int x = 1, y = 2, z = 3;
    x = y = z;                         // assignment is an expression, right-associative
    print("%d %d %d", x, y, z);        // expect: 3 3 3

    int i = 5;
    i = i++;                           // post-increment yields the old value, then the store wins
    print("%d", i);                    // expect: 5
    return 0;
}
