// The element address is computed before the right-hand side runs; if that
// shrinks the array, the store is rejected instead of writing out of bounds.
// throws: index is out of range (the dynamic array changed size)

int xs[..];

int shrink() {
    array_clear(xs);
    return 1;
}

int main() {
    array_push(xs, 0);
    array_push(xs, 0);
    xs[1] = shrink();
    return 0;
}
