// throws: index 2 is out of range for array_insert on an array of length 0 (positions 0 to 0 are allowed)

int main() {
    int xs[..];
    array_insert(xs, 0, 1);
    array_pop(xs);
    array_insert(xs, 2, 1);
    return 0;
}
