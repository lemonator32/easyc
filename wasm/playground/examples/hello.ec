// Welcome to EasyC: C-style syntax, with checked types, pointers and arrays.
// Press Run (Ctrl+Enter). The REPL below keeps its own declarations.

string greet(string who) {
    return "Hello, " + who + "!";
}

int main() {
    print("%s", greet("EasyC"));
    for (int i = 1; i <= 3; i++) {
        print("%d squared is %d", i, i * i);
    }
    return 0;
}
