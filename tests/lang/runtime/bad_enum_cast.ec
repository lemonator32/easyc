// throws: 7 is not a value of enum 'Color'

enum Color { RED, GREEN };

int main() {
    int n = 7;
    Color c = (Color)n;
    return 0;
}
