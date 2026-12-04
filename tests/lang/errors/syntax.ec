// Parse errors recover at statement boundaries, so several are reported.

int main() {
    int a = 1             // error: 4:14 expected ';' after the declaration
    int b = (2 + 3;       // error: 5:19 expected ')' to close '('
    int c = 4;
    return c +;           // error: 7:15 expected an expression, found ';'
}

int ok() {
    Playr q;              // error: 11:5 unknown type name 'Playr'
    return 1;
}
