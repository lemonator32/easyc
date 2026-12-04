// Adds up the numbers the producer sends until it says "done".
int main() {
    int total = 0;
    int received = 0;
    while (true) {
        // Waiting is just a loop: it uses up this agent's slice, and the
        // scheduler runs the others meanwhile.
        while (inbox_size() == 0) {}
        string msg = receive();
        if (msg == "done") break;
        int n;
        if (!parse_int(msg, &n)) throw error{"not a number: " + msg, 1};
        total += n;
        received++;
        print("got %d", n);
    }
    print("received %d numbers, total %d", received, total);
    return total;
}
