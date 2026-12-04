// Errors in global initializers are reported too.
// throws: division by zero

int zero = 0;
int bad = 1 / zero;

int main() {
    return 0;
}
