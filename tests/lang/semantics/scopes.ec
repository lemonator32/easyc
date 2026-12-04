// Block scoping and shadowing.

int value = 1;

int main() {
    print("%d", value);          // expect: 1
    int value = 2;
    {
        int value = 3;
        print("%d", value);      // expect: 3
    }
    print("%d", value);          // expect: 2
    for (int i = 0; i < 2; i++) {
        int value = i * 10;
        print("%d", value);
    }
    // expect: 0
    // expect: 10
    int i = 99;
    print("%d", i);              // expect: 99
    int x = 1;
    {
        int x = x + 1;           // the new x is not in scope in its own initializer
        print("%d", x);          // expect: 2
    }
    return 0;
}
