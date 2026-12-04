// Two imported files exporting the same name: using it is an error.
import "_lib/alpha";
import "_lib/beta";
import "_lib/gamma";

int main() {
    print("%s", NAME);   // error: 7:17 'NAME' is ambiguous: it is exported by both
    Shape s;             // error: 8:5 'Shape' is ambiguous
    return alpha_only();
}
