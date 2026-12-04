// Constant folding and constant expressions in array sizes and case labels.

const int W = 3;
const int H = W * 2 + 1;
const long BIG = 1 << 40;
const double HALF = 1.0 / 2;
const string NAME = "Easy" + "C";

int main() {
    int grid[W * H];
    print("%d %d %d", grid.len, H, BIG);      // expect: 21 7 1099511627776
    print("%g %s %d", HALF, NAME, NAME.len);  // expect: 0.5 EasyC 5
    const int local = 5;
    int arr[local + 1];
    print("%d", arr.len);                     // expect: 6
    print("%d", -9223372036854775807 - 1);    // expect: -9223372036854775808
    ulong top = 18446744073709551615;
    print("%u", top);                         // expect: 18446744073709551615
    return 0;
}
