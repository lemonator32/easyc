// Statement-level errors.

enum Color { RED, GREEN, BLUE };

int no_return(int x) {
    if (x > 0) {
        return 1;
    }
}                            // error: 9:1 function 'no_return' can reach its end without returning a value

void misc(Color c) {
    bool b = false;
    if (b = true) { }        // error: 13:9 assignment cannot be used as a condition; did you mean '=='?
    break;                   // error: 14:5 'break' outside of a loop or switch
    while (true) {
        continue missing;    // error: 16:18 no enclosing loop or switch is labeled 'missing'
    }
    switch (c) {             // error: 18:13 switch on enum 'Color' does not handle GREEN, BLUE
    case RED:
        b = true;            // error: 20:9 case body must end with 'break', 'fallthrough', 'return', 'continue', 'throw' or 'goto'
    }
    switch (1) {
    case 1: break;
    case 1: break;           // error: 24:10 duplicate case label
    }
    const int k = 1;
    k = 2;                   // error: 27:5 cannot assign to constant 'k'
    return 5;                // error: 28:12 void function 'misc' cannot return a value
}

int main() {
    string s = "abc";
    s[0] = 'x';              // error: 33:5 cannot assign to a byte of a string: strings are immutable
    5 = 3;                   // error: 34:5 cannot assign to this expression
    return 0;
}
