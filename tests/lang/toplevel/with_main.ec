// With main: top-level code runs first (imports before this file), then main.
// Imported files' top-level code runs once, even when imported twice.
// exit: 5
import "_lib/greeter";
import "_lib/twice";

print("entry top level, greeting=%s", greeting);    // expect: greeter top level
                                                    // expect: twice top level
                                                    // expect: entry top level, greeting=hello

int main() {
    print("main %d", greet_count);                  // expect: main 1
    return 5;
}
