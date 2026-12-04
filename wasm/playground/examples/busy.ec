// A long computation. The playground runs scripts in a worker, in slices,
// so the page stays responsive: press Stop to interrupt it.

bool is_prime(long n) {
    if (n < 2) return false;
    for (long d = 2; d * d <= n; d++) {
        if (n % d == 0) return false;
    }
    return true;
}

int main() {
    long count = 0;
    for (long n = 2; n < 1500000; n++) {
        if (is_prime(n)) count++;
        if (n % 250000 == 0) print("primes below %d: %d", n, count);
    }
    print("done: %d primes", count);
    return 0;
}
