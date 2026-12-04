// Loops are compiled with the condition at the bottom and fused
// compare-and-branch instructions; these check that they behave as written.

int calls;

int next_limit(int n) {
    calls++;
    return n;
}

int main() {
    // The condition is evaluated before the first iteration, and once more
    // than the body runs.
    int n = 0;
    calls = 0;
    for (int i = 0; i < next_limit(3); i++) n++;
    print("%d %d", n, calls);                      // expect: 3 4

    calls = 0;
    while (next_limit(0) > 0) n++;
    print("%d %d", n, calls);                      // expect: 3 1

    // continue goes to the step, then the condition.
    int s = 0;
    for (int i = 0; i < 10; i++) {
        if (i % 2 == 0) continue;
        s += i;
    }
    print("%d", s);                                // expect: 25

    int w = 0, k = 0;
    while (k < 10) {
        k++;
        if (k > 5) continue;
        w += k;
    }
    print("%d %d", w, k);                          // expect: 15 10

    // Constant conditions.
    int f = 0;
    for (;;) { if (++f == 4) break; }
    while (true) { if (++f == 7) break; }
    while (false) f = 100;
    for (int i = 0; false; i++) f = 200;
    print("%d", f);                                // expect: 7

    // do-while runs the body first.
    int d = 10;
    do { d++; } while (d < 5);
    print("%d", d);                                // expect: 11

    // Nested loops with break and labeled continue.
    int pairs = 0;
    outer: for (int i = 0; i < 5; i++) {
        for (int j = 0; j < 5; j++) {
            if (j > i) continue outer;
            if (i == 4) break outer;
            pairs++;
        }
    }
    print("%d", pairs);                            // expect: 10

    // Counting down, and a long counter.
    int down = 0;
    for (int i = 10; i >= 0; i -= 2) down += i;
    long big = 0;
    for (long i = 4294967290; i < 4294967300; i += 3) big += i - 4294967290;
    print("%d %d", down, big);                     // expect: 30 18

    // for-each over the kinds of sequence.
    int fixed[3] = { 1, 2, 3 };
    int dyn[..];
    array_push(dyn, 10);
    array_push(dyn, 20);
    int total = 0;
    for (int x : fixed) total += x;
    for (int x : dyn) total += x;
    for (int x : fixed[1:3]) total += x;
    for (char c : "hé!") total += 1;
    print("%d", total);                            // expect: 44
    return 0;
}
