// A runtime error in a loop condition (tested at the bottom) reports the
// condition's position.
// throws: index 3 is out of range for an array of length 3

int main() {
    int xs[3] = { 1, 2, 3 };
    int i = 0;
    while (xs[i] > 0) {
        i++;
    }
    return 0;
}
