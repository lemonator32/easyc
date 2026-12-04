// Labeled break and continue on nested loops.

int main() {
    int found_i = -1, found_j = -1;
    outer: for (int i = 0; i < 5; i++) {
        for (int j = 0; j < 5; j++) {
            if (i * j == 6) {
                found_i = i;
                found_j = j;
                break outer;
            }
        }
    }
    print("%d %d", found_i, found_j);   // expect: 2 3

    int pairs = 0;
    rows: for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) {
            if (j > i) { continue rows; }
            pairs++;
        }
    }
    print("%d", pairs);                 // expect: 10

    int k = 0;
    loop: while (true) {
        switch (k) {
        case 3:
            break loop;
        default:
            k++;
            continue loop;
        }
    }
    print("%d", k);                     // expect: 3
    return 0;
}
