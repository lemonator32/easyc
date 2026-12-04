// throws: value 300 does not fit in 'byte'

int main() {
    int n = 300;
    byte b = (byte)n;
    return b;
}
