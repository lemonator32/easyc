// Calls and returns: naive recursive Fibonacci.
int fib(int n) {
    if (n < 2) return n;
    return fib(n - 1) + fib(n - 2);
}

int main() {
    print("%d", fib(32));
    return 0;
}

// output: 2178309
