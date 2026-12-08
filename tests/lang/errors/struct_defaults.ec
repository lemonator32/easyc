// Misuse of struct member defaults (spec 3.8.1).

struct S {
    int a = 1;
    int b;
    string s = 5;            // error: 6:16 in the default value of 'S.s'
    int xs[..] = {1, 2};     // error: 7:18 member 'xs' cannot have a default value: it holds a dynamic array or map
    int m(S *self) { return self->a; }
};

struct Late {
    int v = later;           // error: 12:13 global 'later' is used before its declaration
};
int later = 3;

struct Loop {
    int a = Loop.b;          // error: 17:13 the default value of 'Loop.a' depends on itself
    int b = Loop.a;
};

enum Color { RED };

int main() {
    S s;
    S.a = 2;                 // error: 25:5 cannot assign to 'S.a': default values are immutable
    print("%d", S.b);        // error: 26:19 member 'b' of struct 'S' has no default value
    print("%d", S.zz);       // error: 27:19 struct 'S' has no member named 'zz'
    print("%d", Color.RED);  // error: 28:17 'Color' is not a struct
    s.m = S.m;
    m(&s);                   // error: 30:5 undeclared identifier 'm'
    return 0;
}
