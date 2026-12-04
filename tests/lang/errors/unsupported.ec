// Features planned for later milestones give clear errors, never crashes.

struct Node {
    int value;
};

int main() {
    Node *p = new(arena) Node;   // error: 8:18 arena allocation with new(arena) is not supported yet
    return 0;
}
