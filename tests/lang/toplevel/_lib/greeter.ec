// An imported file with top-level code. Its main never runs.
export string greeting = "";
export int greet_count = 0;

greeting = "hello";
greet_count++;
print("greeter top level");

int main() {
    print("greeter main must not run");
    return 1;
}
