// Globals: order independence, initialization order, constants, auto.

const int SIZE = 4;
int table[SIZE];
int counter = start_value();
auto ratio = 0.5;
string greeting = "hi";
int later = early + 1;  // initializers run in textual order: early is still 0 here
int early = 10;

int start_value() {
    return SIZE * 10;
}

void bump() {
    counter++;
}

int main() {
    bump();
    bump();
    table[SIZE - 1] = 9;
    print("%d %d %g %s %d %d", counter, table.len, ratio, greeting, table[3], later);
    // expect: 42 4 0.5 hi 9 1
    print("%d", early);  // expect: 10
    return 0;
}
