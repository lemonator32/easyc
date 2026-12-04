// throws: key 42 is not in the map
struct P { int hp; };
int main() {
    P ps[int];
    ps[42].hp -= 1;
    return 0;
}
