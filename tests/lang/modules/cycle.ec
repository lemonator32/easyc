// Files that import each other can call each other.
import "_lib/ping";
import "_lib/pong";

int main() {
    print("%s %s %s", ping(0), ping(3), pong(4));   // expect: ping pong pong
    print("%d", ping_count);                        // expect: 5
    return 0;
}
