// A name declared in the importing file hides imported ones, which also
// resolves an ambiguity.
import "_lib/alpha";
import "_lib/beta";

const string NAME = "local";

int main() {
    print("%s %d", NAME, alpha_only());   // expect: local 1
    return 0;
}
