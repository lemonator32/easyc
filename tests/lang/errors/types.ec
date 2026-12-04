// Type errors: no implicit narrowing, no mixed signedness, bool conditions.

int main() {
    int a = 3.14;            // error: 4:13 cannot implicitly convert a floating-point constant to 'int'
    long l = 5;
    int n = l;               // error: 6:13 cannot convert 'long' to 'int' in the initialization of 'n' (use an explicit cast: (int)value)
    uint u = 1;
    int m = n + u;           // error: 8:13 mismatched types 'int' and 'uint' for '+' (mixing signed and unsigned
    if (n) { }               // error: 9:9 cannot convert 'int' to 'bool' as the condition of 'if' (conditions must be bool
    string s = 5;            // error: 10:16 cannot convert integer constant to 'string' in the initialization of 's' (use to_string()
    byte b = 300;            // error: 11:14 integer constant 300 does not fit in 'byte'
    float f = n;             // error: 12:15 cannot convert 'int' to 'float'
    char c = 65;             // error: 13:14 cannot convert integer constant to 'char'
    bool ok = n == "x";      // error: 14:15 mismatched types 'int' and 'string' for '=='
    return 0;
}
