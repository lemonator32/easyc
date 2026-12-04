// throws: integer overflow: 9223372036854775807 + 1 does not fit in 'long'

int main() {
    long x = 9223372036854775806;
    x++;
    print("%d", x);    // expect: 9223372036854775807
    long y = x + 1;
    return 0;
}
