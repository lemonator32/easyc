// An uncaught throw ends the program with its message and trace; defers run.
// throws: out of fuel
// expect: cleanup

void burn() {
    throw error{"out of fuel", 3};
}

int main() {
    defer print("cleanup");
    burn();
    return 0;
}
