// Used by the cli/runtime-error test: an uncaught error and its trace.

int divide(int a, int b) {
    return a / b;
}

int main() {
    return divide(1, 0);
}
