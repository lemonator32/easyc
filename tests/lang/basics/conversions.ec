// Implicit widening and explicit, checked casts.

int main() {
    int8 small = -5;
    int widened = small;              // signed widening
    byte b = 200;
    int from_byte = b;                // unsigned -> wider signed
    long l = widened;
    double d = 7;                     // integer constant -> double
    double d2 = widened;              // int -> double
    float f = 1.5;
    double d3 = f;                    // float -> double
    print("%d %d %d %g %g %g", widened, from_byte, l, d, d2, d3);   // expect: -5 200 -5 7 -5 1.5

    print("%d", (int)3.99);           // expect: 3
    print("%d", (int)-3.99);          // expect: -3
    print("%d", (byte)255);           // expect: 255
    double x = 2.5;
    print("%d", (int)x);              // expect: 2
    print("%d", (int)'A');            // expect: 65
    print("%c", (char)97);            // expect: a
    print("%d", (int)true);           // expect: 1
    long big = 123;
    int narrowed = (int)big;
    print("%d", narrowed);            // expect: 123
    return 0;
}
