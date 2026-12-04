// Integer and floating-point arithmetic, precedence, and compound assignment.

int main() {
    int a = 7;
    int b = 3;
    print("%d %d %d %d %d", a + b, a - b, a * b, a / b, a % b);   // expect: 10 4 21 2 1
    print("%d %d", -a / b, -a % b);                                // expect: -2 -1
    print("%d", 2 + 3 * 4 - (10 - 4) / 2);                         // expect: 11
    int c = 10;
    c += 5;
    c -= 3;
    c *= 2;
    c /= 4;
    c %= 4;
    print("%d", c);                                                // expect: 2
    c = 6;
    c <<= 2;
    c |= 1;
    c &= 0x1D;
    c ^= 0xFF;
    c >>= 1;
    print("%d", c);                                                // expect: 115
    double d = 1.5;
    d *= 4;
    d -= 0.5;
    print("%.2f %g", d, d / 2);                                    // expect: 5.50 2.75
    float f = 0.25;
    f += 1.0;
    print("%f", f);                                                // expect: 1.250000
    long big = 3000000000;
    print("%d", big * 3);                                          // expect: 9000000000
    uint u = 4000000000;
    print("%u %x %X %o", u, 255, 255, 8);                          // expect: 4000000000 ff FF 10
    int i = 0;
    int j = i++ + ++i;
    print("%d %d", i, j);                                          // expect: 2 2
    print("%d %d", ~0, ~5);                                        // expect: -1 -6
    print("%d", 1_000_000 + 0b101 + 0x10);                         // expect: 1000021
    return 0;
}
