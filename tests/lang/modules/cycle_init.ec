// In an import cycle, reading a global of a file whose initializers have not
// run yet is an error.
import "_lib/cyc_a";

int main() {
    return a_val;
}
// throws: _lib/cyc_a.ec' is used before that file is initialized
