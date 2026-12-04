// Array indexing: the sieve of Eratosthenes, repeated.
int main() {
    int count = 0;
    bool composite[..];
    for (int round = 0; round < 10; round++) {
        array_clear(composite);
        for (int i = 0; i < 1000000; i++) array_push(composite, false);
        count = 0;
        for (int i = 2; i < 1000000; i++) {
            if (!composite[i]) {
                count++;
                for (int j = i * 2; j < 1000000; j += i) composite[j] = true;
            }
        }
    }
    print("%d", count);
    return 0;
}

// output: 78498
