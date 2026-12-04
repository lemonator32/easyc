// Importing a file does not make its imports visible to your importers.
import "_lib/user_a";

int main() {
    return count;   // error: 5:12 undeclared identifier 'count'
}
