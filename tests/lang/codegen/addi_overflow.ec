// Overflow in an immediate addition reports the operation as written.
// throws: integer overflow: -2147483648 - 1 does not fit in 'int'

int main() {
    int x = -2147483647;
    x--;
    print("%d", x);    // expect: -2147483648
    x -= 1;
    return 0;
}
