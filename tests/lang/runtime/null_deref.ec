// throws: null pointer dereference
struct P { int x; };
int main() {
    P *p = NULL;
    return p->x;
}
