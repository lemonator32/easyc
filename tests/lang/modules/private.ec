// Only exported declarations are visible to the importing file.
import "_lib/geo";

int main() {
    return helper(1);   // error: 5:12 undeclared identifier 'helper'
}
