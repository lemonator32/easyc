// wrapping_add/sub/mul opt out of overflow checks.

int main() {
    int max = 2147483647;
    print("%d", wrapping_add(max, 1));      // expect: -2147483648
    byte b = 0;
    print("%d", wrapping_sub(b, 1));        // expect: 255
    uint u = 65536;
    print("%u", wrapping_mul(u, u));        // expect: 0
    print("%d", wrapping_add(250, 10));     // expect: 260
    return 0;
}
