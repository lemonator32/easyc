// Recursion, mutual recursion, and deep (but bounded) call chains.

int fact(int n) {
    return n <= 1 ? 1 : n * fact(n - 1);
}

bool is_even(int n) {
    if (n == 0) { return true; }
    return is_odd(n - 1);
}

bool is_odd(int n) {
    if (n == 0) { return false; }
    return is_even(n - 1);
}

long depth(long n) {
    if (n == 0) { return 0; }
    return 1 + depth(n - 1);
}

int main() {
    print("%d", fact(10));                    // expect: 3628800
    print("%s %s", is_even(10), is_odd(7));   // expect: true true
    print("%d", depth(50000));                // expect: 50000
    return 0;
}
