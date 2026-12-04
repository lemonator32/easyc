// Arena allocation (docs/ARENAS.md): zero values, initializers, slices,
// large allocations, several types, and reuse after arena_reset.

enum Kind { WARRIOR = 1, MAGE = 2 };

struct Player {
    string name;
    int hp;
    Kind kind;
    int tags[..];
};

struct Pair { int a; int b; };

Player *kept; // a GC global holding an arena pointer

int main() {
    Arena *arena = arena_create(64); // small chunks: allocations span several
    defer arena_destroy(arena);

    Player *p = new(arena) Player;
    print("%s|%d|%d|%d", p->name, p->hp, (int)p->kind, p->tags.len);
    // expect: |0|1|0
    p->name = "ann";
    array_push(p->tags, 7);
    int *hp = &p->hp;
    *hp = 12;
    kept = p;

    Player *q = new(arena) Player{ .name = "bob", .hp = 3 };
    print("%s %d %d", q->name, q->hp, (int)q->kind);
    // expect: bob 3 1

    Pair ps[] = new(arena) Pair[20];
    for (int i = 0; i < ps.len; i++) ps[i] = Pair{ i, i * i };
    int sum = 0;
    for (Pair x : ps) sum += x.b;
    print("%d %d", ps.len, sum);
    // expect: 20 2470

    int big[] = new(arena) int[1000]; // larger than a chunk: a chunk of its own
    big[999] = 9;
    Kind kinds[] = new(arena) Kind[3];
    print("%d %d %d", big[999], big[0], (int)kinds[2]);
    // expect: 9 0 1

    int none[] = new(arena) int[0];
    print("%d", none.len);
    // expect: 0

    print("%s %d %d", kept->name, kept->hp, kept->tags[0]);
    // expect: ann 12 7

    // Reset reuses the memory; new allocations are zeroed again.
    for (int round = 0; round < 50; round++) {
        arena_reset(arena);
        int xs[] = new(arena) int[4];
        if (xs[0] != 0 || xs[3] != 0) print("not zeroed");
        xs[0] = round;
        xs[3] = round;
        Player *r = new(arena) Player;
        if (r->hp != 0 || r->name != "" || (int)r->kind != 1) print("not zero");
        r->hp = round;
    }
    print("done");
    // expect: done

    Arena *other = arena_create(0);
    Arena *same = other;
    print("%s %s", other == same ? "equal" : "different", other == arena ? "equal" : "different");
    // expect: equal different
    arena_destroy(other);
    return 0;
}
