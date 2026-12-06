// Misuse of the method-call operators '.:' and '->:'.

struct Other { int x; };

typedef int (*OkFn)(Obj *self);
typedef int (*WrongFn)(Other *self);
typedef int (*NoArgFn)();
typedef int (*IntFn)(int a);

struct Obj {
    int x;
    OkFn ok;
    WrongFn wrong;
    NoArgFn nothing;
    IntFn byval;
};

Obj make() { Obj o; return o; }

int main() {
    Obj o;
    Obj *p = &o;
    o->:ok();                // error: 23:5 '->:' needs a pointer to a struct, but this is 'Obj'; use '.:' on a struct value
    p.:ok();                 // error: 24:5 '.:' needs a struct value, but this is 'Obj *'; use '->:' on a pointer
    o.:x();                  // error: 25:8 '.:' needs a method (a function-pointer member), but 'x' is 'int'
    o.:wrong();              // error: 26:8 '.:' can only call a method whose first parameter is a pointer to 'Obj'; 'wrong' is 'int (*)(Other *)'
    o.:nothing();            // error: 27:8 '.:' can only call a method whose first parameter is a pointer to 'Obj'; 'nothing' is 'int (*)()'
    p->:byval();             // error: 28:9 '->:' can only call a method whose first parameter is a pointer to 'Obj'; 'byval' is 'int (*)(int)'
    o.:ok(1);                // error: 29:5 method 'ok' expects 0 arguments after the receiver but 1 was given
    o.:missing();            // error: 30:8 struct 'Obj' has no member named 'missing'
    make().:ok();            // error: 31:5 '.:' passes the receiver's address, so it needs a variable, member or element; store this value in a variable first
    return 0;
}
