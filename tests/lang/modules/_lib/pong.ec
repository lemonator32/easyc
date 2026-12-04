// Imports the file that imports it: circular imports are allowed.
import "ping";

export string pong(int n) {
    if (n == 0) return "pong";
    return ping(n - 1);
}
