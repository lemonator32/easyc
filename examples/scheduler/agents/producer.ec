// Sends the first squares to the consumer, then a final "done".
int main() {
    for (int i = 1; i <= 5; i++) {
        send("consumer", to_string(i * i));
        print("sent %d", i * i);
        // Busy work between messages: the scheduler switches agents when a
        // slice of instructions runs out, wherever the script happens to be.
        long spin = 0;
        for (int k = 0; k < 400; k++) { spin += k; }
    }
    send("consumer", "done");
    return 0;
}
