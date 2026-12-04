// The script for the embedding comparison (see easyc_host.c).
// log_line and host_add are native functions the host registers.

export int score(string name, int seconds) {
    log_line("scoring " + name);
    if (seconds <= 0) throw error{ .message = "seconds must be positive", .code = 2 };
    return host_add(100, 300 - seconds);
}

export int inc(int x) { return x + 1; }

export int sum_native(int n) {
    int total = 0;
    for (int i = 0; i < n; i++) total = host_add(total, 1);
    return total;
}
