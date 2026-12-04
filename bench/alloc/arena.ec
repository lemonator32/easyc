// Per-frame temporary data from an arena, reset each frame: build a list of
// 500 nodes and a scratch array. Compare with new.ec.
struct Node { int id; double weight; Node *next; };

int main() {
    long total = 0;
    Arena *arena = arena_create(0);
    for (int frame = 0; frame < 4000; frame++) {
        arena_reset(arena);
        Node *list = NULL;
        for (int i = 0; i < 500; i++) {
            Node *n = new(arena) Node;
            n->id = i;
            n->weight = 0.5;
            n->next = list;
            list = n;
        }
        int scratch[] = new(arena) int[256];
        scratch[255] = frame;
        for (Node *n = list; n != NULL; n = n->next) total += n->id;
        total += scratch[255];
    }
    arena_destroy(arena);
    print("%d", total);
    return 0;
}

// output: 506998000
