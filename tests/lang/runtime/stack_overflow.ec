// throws: stack overflow

int forever(int n) {
    return forever(n + 1) + 1;
}

int main() {
    return forever(0);
}
