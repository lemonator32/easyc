// Never finishes: the scheduler stops it when its CPU allowance runs out.
int main() {
    long n = 0;
    while (true) { n++; }
    return 0;
}
