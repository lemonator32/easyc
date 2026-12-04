// Statements planned for milestone 2 are rejected by the parser.

int main() {
    defer print("x");        // error: 4:5 'defer' is not supported yet (planned for milestone 2)
    goto done;               // error: 5:5 'goto' is not supported yet
    try {                    // error: 6:5 'try' is not supported yet
        return 1;
    }
    return 0;
}
