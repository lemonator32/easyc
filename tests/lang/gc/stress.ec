// Allocate far more than stays live; the collector must keep live data
// intact (including data reachable only through pointers, slices and boxes).

struct Node {
    int value;
    Node *next;
    string label;
};

Node *keep;

int main() {
    int total = 0;
    int *box = NULL;
    for (int round = 0; round < 200; round++) {
        Node *list = NULL;
        for (int i = 0; i < 200; i++) {
            Node *n = new Node;
            n->value = i;
            n->label = "node " + to_string(i);
            n->next = list;
            list = n;
        }
        int xs[] = new int[100];
        xs[99] = round;
        string garbage = string_repeat("x", 100);
        total += list->value + xs[99] + garbage.len;
        if (round == 50) {
            keep = list;
            int local = 1234;
            box = &local;
        }
    }
    int count = 0;
    for (Node *n = keep; n != NULL; n = n->next) count++;
    print("%d %d %s %d", total, count, keep->label, *box);
    // expect: 79700 200 node 199 1234
    return 0;
}
