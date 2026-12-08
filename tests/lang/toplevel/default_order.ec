// A struct created before top-level code computes its defaults throws.
// throws: the default value of 'Late.v' is used before it is computed

int seed() { return 5; }

Late early;                 // the defaults of Late are computed further down
print("never");

struct Late {
    int v = seed();
};
