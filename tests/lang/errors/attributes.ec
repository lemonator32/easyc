// Malformed and misplaced attributes.

struct A {
    [[delegate(1)]] A *p;            // error: 4:15 attribute 'delegate' takes no arguments
};

struct B {
    [[unknown]] int x;               // error: 8:7 unknown attribute 'unknown'
};

struct C {
    [[delegate]] [[delegate]] C *p;  // error: 12:20 duplicate attribute 'delegate'
};

struct E {
    [[]] int x;
};

[[delegate]] int g;                  // error: 19:3 '[[delegate]]' can only be applied to a struct member

int main() {
    [[delegate]] int x = 1;          // error: 22:7 '[[delegate]]' can only be applied to a struct member
    [[]] x++;
    return 0;
}

struct D {
    [[delegate C *p;                 // error: 28:15 expected ']' to close the attribute (attributes end with ']]')
};                                   // error: 29:1 expected a declaration, found '}'
