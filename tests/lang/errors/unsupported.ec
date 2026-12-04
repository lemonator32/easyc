// Features planned for later milestones give clear errors, never crashes.

struct Node {
    int value;
};

int main() {
    Node *p;                 // error: 8:10 pointer types are not supported yet
    int s[] = {1, 2};        // error: 9:10 slices (T name[]) are not supported yet
    Node n = new Node;       // error: 10:14 'new' is not supported yet
    int v = NULL;            // error: 11:13 NULL is not supported yet
    return 0;
}
