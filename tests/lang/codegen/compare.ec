// Fused comparisons (in conditions) must agree with comparisons as values,
// for every kind, including NaN and immediates of unsigned types.

int side;

int bump() {
    side++;
    return side;
}

enum Color { RED, GREEN, BLUE };

int main() {
    double nan = 0.0 / 0.0;
    int hits = 0;
    if (nan < 1.0) hits += 1;
    if (nan >= 1.0) hits += 2;
    if (nan == nan) hits += 4;
    if (nan != nan) hits += 8;
    if (!(nan < 1.0)) hits += 16;
    bool lt = nan < 1.0, ne = nan != nan;
    print("%d %d %d", hits, (int)lt, (int)ne);     // expect: 24 0 1

    float f = 1.5;
    if (f > 1.0) print("float");                   // expect: float

    uint u = 3;
    if (u < 5) print("uint < 5");                  // expect: uint < 5
    ulong big = 18446744073709551615;
    if (big > 5) print("ulong max > 5");           // expect: ulong max > 5
    byte b = 255;
    if (b == 255) print("byte 255");               // expect: byte 255

    int neg = -7;
    if (neg < -6 && neg >= -7) print("negative immediates");  // expect: negative immediates
    long l = -3000000000;
    if (l < -2147483648) print("beyond int32");    // expect: beyond int32

    string s = "abc";
    if (s == "abc") print("string ==");            // expect: string ==
    if (s < "abd") print("string <");              // expect: string <
    char c = 'x';
    if (c > 'a') print("char");                    // expect: char
    bool t = true;
    if (t == true) print("bool");                  // expect: bool
    Color col = BLUE;
    if (col == BLUE) print("enum");                // expect: enum
    int *p = NULL;
    if (p == NULL) print("null");                  // expect: null

    // The left operand is read before the right one changes it.
    side = 5;
    if (side < bump()) print("left first");        // expect: left first

    // Immediates in arithmetic.
    int x = 10;
    x += 5;
    x -= 20;
    int y = x + 2147483647 - 2147483647;
    print("%d %d %d", x, y, x - -3);               // expect: -5 -5 -2
    return 0;
}
