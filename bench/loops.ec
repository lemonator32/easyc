// Integer arithmetic, comparisons and branches in nested loops.
int main() {
    long sum = 0;
    for (int i = 0; i < 3000; i++) {
        for (int j = 0; j < 3000; j++) {
            if ((i ^ j) % 3 == 0) sum += i - j;
            else sum += 1;
        }
    }
    print("%d", sum);
    return 0;
}

// output: 5998056
