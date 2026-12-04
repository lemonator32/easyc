// Misusing arenas is a load-time error.

struct Node { int value; };

int main() {
    Arena a;                         // error: 6:5 'Arena' is a handle type; it can only be used through a pointer
    Arena *ar = arena_create(0);
    int b = *ar;                     // error: 8:13 cannot dereference a 'Arena *': it is a handle
    Node *n = new(5) Node;           // error: 9:19 as the arena of 'new'
    Arena *x = new Arena;            // error: 10:20 handle type
    Node *m = new(ar) Node[2];       // error: 11:15 cannot convert 'Node[]' to 'Node *'
    arena_reset(n);                  // error: 12:17 in argument 1 of 'arena_reset'
    return 0;
}
