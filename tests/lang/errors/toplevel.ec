// Errors in top-level code.

print("%d", later);         // error: 3:13 global 'later' is used before its declaration; top-level code runs in order
int later = 5;

return;                     // error: 6:1 return cannot be used in top-level code
defer print("x");           // error: 7:1 defer cannot be used in top-level code
goto done;                  // error: 8:1 goto cannot be used in top-level code

{
    int x = 1;
}
print("%d", x);             // error: 13:13 undeclared identifier 'x'

int main() {
    return 0;
}
