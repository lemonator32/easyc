// throws: shift count 32 is out of range for 'int'

int main() {
    int one = 1;
    int n = 32;
    return one << n;
}
