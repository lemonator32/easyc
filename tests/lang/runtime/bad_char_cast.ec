// throws: 55296 is not a valid Unicode code point

int main() {
    int n = 0xD800;
    char c = (char)n;
    return 0;
}
