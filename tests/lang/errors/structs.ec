// Struct definition errors.

struct A {                   // error: 3:8 struct 'A' contains itself by value
    B inner;
};

struct B {
    A outer;
};

struct C {
    int x;
    int x;                   // error: 13:9 duplicate member 'x' in struct 'C'
};

struct D {
    string name;
};

int main() {
    D a;
    D b;
    bool same = a == b;      // error: 23:17 '==' is not defined for struct 'D' because it contains strings or dynamic arrays
    C c = { .y = 1 };        // error: 24:13 struct 'C' has no member named 'y'; did you mean 'x'?
    return 0;
}
