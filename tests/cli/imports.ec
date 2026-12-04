// Run with -I tests/cli/_inc: greeting.ec is found through the search path.
import "greeting";

int main() {
    print("%s", greeting("CLI"));
    return 0;
}
