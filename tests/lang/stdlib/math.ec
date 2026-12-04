// Math library functions and generic numeric helpers.

int main() {
    print("%g %g %g", sqrt(16.0), pow(2.0, 10.0), hypot(3.0, 4.0));   // expect: 4 1024 5
    print("%g %g %g %g", floor(-1.5), ceil(-1.5), round(2.5), trunc(-2.7)); // expect: -2 -1 3 -2
    print("%.4f %.4f", sin(M_PI / 2.0), cos(0.0));                    // expect: 1.0000 1.0000
    print("%.4f %g", log(M_E), log10(1000.0));                        // expect: 1.0000 3
    print("%g %g", fmod(7.5, 2.0), atan2(0.0, 1.0));                  // expect: 1.5 0
    print("%d %d", (int)is_nan(sqrt(-1.0)), (int)is_inf(1.0 / 0.0)); // expect: 1 1

    print("%d %d %d", abs(-5), min(3, 9), max(3, 9));                 // expect: 5 3 9
    print("%d %d %d", clamp(15, 0, 10), clamp(-3, 0, 10), clamp(4, 0, 10)); // expect: 10 0 4
    print("%g %g", abs(-2.5), max(1.5, 2));                           // expect: 2.5 2
    long big = 5000000000;
    print("%d", min(big, 7));                                         // expect: 7
    return 0;
}
