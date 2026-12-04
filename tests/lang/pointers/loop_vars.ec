// Each loop iteration has its own variable, even when its address escapes.

int main() {
    int *ps[3];
    for (int i = 0; i < 3; i++) {
        ps[i] = &i;
    }
    print("%d %d %d", *ps[0], *ps[1], *ps[2]);
    // expect: 0 1 2

    int vals[3] = {7, 8, 9};
    int *qs[3];
    int k = 0;
    for (int v : vals) {
        qs[k] = &v;
        k++;
    }
    *qs[0] = 70;
    print("%d %d %d / %d", *qs[0], *qs[1], *qs[2], vals[0]);
    // expect: 70 8 9 / 7

    int *rs[2];
    for (int j = 0; j < 2; j++) {
        int x = j * 10;
        rs[j] = &x;
    }
    print("%d %d", *rs[0], *rs[1]);
    // expect: 0 10
    return 0;
}
