// Name resolution errors with suggestions.

struct Player {
    int health;
};

int compute(int value) {
    return valeu * 2;        // error: 8:12 undeclared identifier 'valeu'; did you mean 'value'?
}

int main() {
    Player p;
    p.healht = 3;            // error: 13:7 struct 'Player' has no member named 'healht'; did you mean 'health'?
    Player q;
    int x = 1;
    int x = 2;               // error: 16:9 redefinition of 'x'
    undefined_fn(1);         // error: 17:5 undeclared identifier 'undefined_fn'
    return compute(1, 2);    // error: 18:12 'compute' expects 1 argument but 2 were given
}

void compute2() {}
int compute2;                // error: 22:5 redefinition of 'compute2'
void print() {}              // error: 23:6 'print' is a built-in function and cannot be redefined
