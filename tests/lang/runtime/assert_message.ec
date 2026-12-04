// throws: assertion failed: balance must not go negative

int main() {
    int balance = -5;
    assert(balance >= 0, "balance must not go negative");
    return 0;
}
