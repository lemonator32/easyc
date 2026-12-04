// Every import of a file shares one module: initializers run once, imported
// files first, and globals are shared.
import "_lib/user_a";
import "_lib/user_b";
import "_lib/../_lib/counter";   // expect: counter initialized

int mine = count;

int main() {
    // counter ran first (once), then user_a, then user_b, then this file.
    print("%d %d %d", a_value, b_value, mine);     // expect: 101 102 102
    print("%d %d %d", from_a(), from_b(), count);  // expect: 103 104 104
    return 0;
}
