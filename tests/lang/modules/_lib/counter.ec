// Imported by several files: it is loaded once and its state is shared.
export int count = announce();

int announce() {
    print("counter initialized");
    return 100;
}

export int counter_next() {
    count++;
    return count;
}
