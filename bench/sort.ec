// Dynamic arrays, function pointers and swaps: quicksort with a comparator.
typedef int (*Cmp)(int a, int b);

int ascending(int a, int b) { return a - b; }

void quicksort(int xs[], int lo, int hi, Cmp cmp) {
    while (lo < hi) {
        int pivot = xs[(lo + hi) / 2];
        int i = lo, j = hi;
        while (i <= j) {
            while (cmp(xs[i], pivot) < 0) i++;
            while (cmp(xs[j], pivot) > 0) j--;
            if (i <= j) {
                int t = xs[i]; xs[i] = xs[j]; xs[j] = t;
                i++; j--;
            }
        }
        if (j - lo < hi - i) { quicksort(xs, lo, j, cmp); lo = i; }
        else { quicksort(xs, i, hi, cmp); hi = j; }
    }
}

int main() {
    int xs[..];
    uint seed = 12345;
    for (int i = 0; i < 300000; i++) {
        seed = wrapping_add(wrapping_mul(seed, (uint)1103515245), (uint)12345);
        array_push(xs, (int)(seed >> 8) % 1000000);
    }
    quicksort(xs, 0, (int)xs.len - 1, ascending);
    for (int i = 1; i < (int)xs.len; i++) assert(xs[i - 1] <= xs[i], "sorted");
    print("%d %d %d", xs[0], xs[150000], xs[299999]);
    return 0;
}

// output: 0 492345 999995
