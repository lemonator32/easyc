// to_string and print formatting of every scalar type.

int main() {
    print("%s", to_string(42));          // expect: 42
    print("%s", to_string(-7));          // expect: -7
    print("%s", to_string(0.1));         // expect: 0.1
    print("%s", to_string(100.0));       // expect: 100.0
    print("%s", to_string(1.0 / 3.0));   // expect: 0.3333333333333333
    print("%s", to_string(1e21));        // expect: 1e+21
    print("%s", to_string(2.5e-7));      // expect: 2.5e-07
    float f = 0.1;
    print("%s", to_string(f));           // expect: 0.1
    print("%s", to_string(true));        // expect: true
    print("%s", to_string('z'));         // expect: z
    print("%s", to_string(-0.0));        // expect: -0.0
    double zero = 0.0;
    print("%s %s %s", to_string(1.0 / zero), to_string(-1.0 / zero), to_string(zero / zero));
    // expect: inf -inf nan
    print("[%5d][%-5d][%05d][%+d][% d]", 42, 42, 42, 42, 42);  // expect: [   42][42   ][00042][+42][ 42]
    print("[%8.3f][%-8.2e][%.0f]", 3.14159, 1234.5, 2.5);      // expect: [   3.142][1.23e+03][2]
    print("[%6s][%-6s][%.2s]", "ab", "ab", "abcdef");          // expect: [    ab][ab    ][ab]
    print("[%#x][%#o][%.3d]", 255, 8, 7);                      // expect: [0xff][010][007]
    print("%s %s %c %%", true, false, 'é');                    // expect: true false é %
    print("%x", -1);                                           // expect: ffffffff
    print("%7.2f|%-7g|", 1.0 / zero, zero / zero);             // expect:     inf|nan    |
    return 0;
}
