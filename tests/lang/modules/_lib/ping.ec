import "pong";

export int ping_count = 0;

export string ping(int n) {
    ping_count++;
    if (n == 0) return "ping";
    return pong(n - 1);
}
