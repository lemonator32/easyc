// throws: copy: the destination has 2 elements but the source has 3
int main() {
    int a[] = {1, 2, 3};
    int b[] = new int[2];
    copy(b, a);
    return 0;
}
