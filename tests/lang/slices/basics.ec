// Slices view arrays, dynamic arrays and new arrays; they are bounds-checked.

int sum(const int xs[]) {
    int s = 0;
    for (int x : xs) s += x;
    return s;
}

void fill(int xs[], int v) {
    for (int i = 0; i < xs.len; i++) xs[i] = v + i;
}

int main() {
    int arr[5] = {1, 2, 3, 4, 5};
    print("%d %d", sum(arr), sum(arr[1:3]));     // expect: 15 5

    int s[] = arr[2:];
    s[0] = 30;                                  // writes through to arr
    print("%d %d %d", arr[2], s.len, s[2]);     // expect: 30 3 5

    fill(arr[:2], 100);
    print("%d %d %d", arr[0], arr[1], arr[2]);  // expect: 100 101 30

    int d[..] = {7, 8, 9};
    int ds[] = d;
    ds[1] = 80;
    print("%d %d", d[1], sum(d));               // expect: 80 96

    int n[] = new int[4];
    fill(n, 10);
    print("%d %d %d", n.len, n[3], sum(n[1:])); // expect: 4 13 36

    int lit[] = {3, 1, 4, 1, 5};
    int copy_of[] = new int[lit.len];
    copy(copy_of, lit);
    lit[0] = 0;
    print("%d %d", copy_of[0], sum(copy_of));   // expect: 3 14

    int empty[];
    print("%d %d", empty.len, sum(empty));      // expect: 0 0

    string words[] = new string[2];
    words[0] = "hi";
    print("[%s][%s]", words[0], words[1]);      // expect: [hi][]
    return 0;
}
