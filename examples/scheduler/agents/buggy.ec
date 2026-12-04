// Fails with an uncaught error; the host reports it with the script's trace.
int average(int xs[]) {
    int sum = 0;
    for (int i = 0; i <= xs.len; i++) { sum += xs[i]; } // off by one
    return sum / xs.len;
}

int main() {
    int xs[] = { 3, 4, 5 };
    print("average %d", average(xs));
    return 0;
}
