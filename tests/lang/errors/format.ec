// print formats are type-checked at load time.

int main() {
    int n = 1;
    double d = 2.0;
    string s = "x";
    print("%d", d);          // error: 7:17 '%d' expects an integer but the argument is 'double' (use %f, %g or %e for floating-point)
    print("%s", n);          // error: 8:17 '%s' expects a string or bool but the argument is 'int'
    print("%d %d", n);       // error: 9:5 format string expects 2 arguments but 1 was given
    print(s);                // error: 10:11 the format passed to 'print' must be a string literal
    print("%q", n);          // error: 11:11 unknown format specifier '%q'
    print("%ld", n);         // error: 12:11 length modifiers like '%l' are not needed
    return 0;
}
