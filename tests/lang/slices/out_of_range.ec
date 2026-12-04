// throws: index 3 is out of range for a slice
int main() {
    int arr[5];
    int s[] = arr[1:4];
    s[3] = 1;
    return 0;
}
