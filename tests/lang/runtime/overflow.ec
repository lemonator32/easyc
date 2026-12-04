// Integer overflow throws instead of wrapping.
// throws: integer overflow: 2147483647 + 1 does not fit in 'int'

int main() {
    int x = 2147483647;
    print("before");   // expect: before
    x = x + 1;
    print("after");
    return 0;
}
