// Per-frame temporary data from the collector: build a list of 500 nodes and
// a scratch array each frame, then drop them. Compare with arena.ec.
struct Node { int id; double weight; Node *next; };

int main() {
    long total = 0;
    for (int frame = 0; frame < 4000; frame++) {
        Node *list = NULL;
        for (int i = 0; i < 500; i++) {
            Node *n = new Node;
            n->id = i;
            n->weight = 0.5;
            n->next = list;
            list = n;
        }
        int scratch[] = new int[256];
        scratch[255] = frame;
        for (Node *n = list; n != NULL; n = n->next) total += n->id;
        total += scratch[255];
    }
    print("%d", total);
    return 0;
}

// output: 506998000
