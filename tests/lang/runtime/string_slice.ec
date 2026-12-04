// throws: slice [2:1] is out of range for a string of length 5

int main() {
    string s = "hello";
    int lo = 2, hi = 1;
    print("%s", s[lo:hi]);
    return 0;
}
