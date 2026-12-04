// throws: slice [2:9] is out of range for length 5
int main() {
    int arr[5];
    int lo = 2;
    int hi = 9;
    int s[] = arr[lo:hi];
    return s.len;
}
