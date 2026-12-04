// Errors are values: throw them, catch them, and clean up with defer.
// Runtime faults (division by zero, bad indexes, overflow) are catchable too.

int parse_age(string text) {
    int age;
    if (!parse_int(text, &age)) throw error{"not a number: " + text, 1};
    if (age < 0 || age > 150) throw error{"age out of range: " + text, 2};
    return age;
}

int main() {
    string inputs[] = { "42", "-7", "abc" };
    for (string s : inputs) {
        try {
            print("age %d", parse_age(s));
        } catch (error e) {
            print("rejected (code %d): %s", e.code, e.message);
        }
    }

    int xs[3];
    int i = 3;
    defer print("cleanup runs on every exit path");
    xs[i] = 1;   // uncaught: index out of range, with a stack trace
    return 0;
}
