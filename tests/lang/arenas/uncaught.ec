// throws: arena memory was used after arena_reset or arena_destroy
struct P { int x; };
int main() {
    Arena *a = arena_create(0);
    P *p = new(a) P;
    arena_destroy(a);
    return p->x;
}
