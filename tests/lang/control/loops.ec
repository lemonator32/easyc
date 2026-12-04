// while, do-while, for, for-each, break and continue.

int main() {
    int i = 0;
    int sum = 0;
    while (i < 10) {
        i++;
        if (i % 2 == 0) { continue; }
        sum += i;
    }
    print("%d", sum);                 // expect: 25

    int n = 0;
    do {
        n += 3;
    } while (n < 10);
    print("%d", n);                   // expect: 12

    do { n = -1; } while (false);
    print("%d", n);                   // expect: -1

    int total = 0;
    for (int k = 0; k < 100; k++) {
        if (k == 5) { break; }
        total += k;
    }
    print("%d", total);               // expect: 10

    int a = 0, b = 10;
    for (; a < b; a++) { b--; }
    print("%d %d", a, b);             // expect: 5 5

    int count = 0;
    for (;;) {
        count++;
        if (count == 3) { break; }
    }
    print("%d", count);               // expect: 3

    int squares[5];
    for (int k = 0; k < squares.len; k++) { squares[k] = k * k; }
    string out = "";
    for (int s : squares) { out = out + "[" + to_string(s) + "]"; }
    print("%s", out);                 // expect: [0][1][4][9][16]

    long widened = 0;
    for (long v : squares) { widened += v; }
    print("%d", widened);             // expect: 30
    return 0;
}
