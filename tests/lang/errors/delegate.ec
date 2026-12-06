// Misuse of attributes and [[delegate]].

typedef void (*SpeakFn)(Animal *self);
typedef void (*OtherFn)(Vt *self);

struct Vt {
    SpeakFn speak;
    OtherFn other;
};

struct Animal {
    [[delegate]] Vt *vptr;
    int age;
};

struct NotPtr {
    [[delegate]] int x;      // error: 17:7 '[[delegate]]' member 'x' must be a pointer to a struct, not 'int'
};

struct Two {
    [[delegate]] Vt *a;
    [[delegate]] Vt *b;      // error: 22:7 struct 'Two' already has a '[[delegate]]' member; only one is allowed
};

struct Loop1 { [[delegate]] Loop2 *next; };
struct Loop2 { [[delegate]] Loop1 *next; };

int main() {
    Animal a;
    a.:other();              // error: 30:8 '.:' can only call a method whose first parameter is a pointer to 'Animal'; 'other' is 'void (*)(Vt *)'
    a.:fly();                // error: 31:8 struct 'Animal' has no member named 'fly'
    a.vptr.:speak();         // error: 32:5 '.:' needs a struct value, but this is 'Vt *'; use '->:' on a pointer
    Loop1 l;
    l.:anything();           // error: 34:8 struct 'Loop1' has no member named 'anything'
    return 0;
}
