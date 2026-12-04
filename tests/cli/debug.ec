// Debugged by the cli/debug test (tests/cli/debug_session.txt).
int calls = 0;

int add(int a, int b) {
    int s = a + b;
    calls++;
    return s;
}

int main() {
    int total = 0;
    for (int i = 0; i < 3; i++) {
        total = add(total, i);
    }
    print("total %d", total);
    int xs[2] = {1, 2};
    return xs[total];
}
