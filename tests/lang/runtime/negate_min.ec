// throws: integer overflow: -(-128) does not fit in 'int8'

int main() {
    int8 v = -128;
    v = -v;
    return 0;
}
