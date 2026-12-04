// Using arena memory after arena_reset or arena_destroy throws, through
// every kind of access; the stale pointers stay ordinary values.

struct Item { int id; string name; };

int main() {
    Arena *arena = arena_create(0);
    Item *it = new(arena) Item{ .id = 1, .name = "one" };
    int *id = &it->id;
    int xs[] = new(arena) int[8];
    string words[] = new(arena) string[2];
    words[0] = "a";
    words[1] = "b";
    print("%s", string_join(words, ","));
    // expect: a,b
    arena_reset(arena);

    try { print("%d", it->id); } catch (error e) { print("load: %s", e.message); }
    // expect: load: arena memory was used after arena_reset or arena_destroy
    try { it->id = 2; } catch (error e) { print("store: %s", e.message); }
    // expect: store: arena memory was used after arena_reset or arena_destroy
    try { print("%d", *id); } catch (error e) { print("member: %s", e.message); }
    // expect: member: arena memory was used after arena_reset or arena_destroy
    try { xs[3] = 1; } catch (error e) { print("slice: %s", e.message); }
    // expect: slice: arena memory was used after arena_reset or arena_destroy
    try { int sub[] = xs[2:4]; print("%d", sub[0]); } catch (error e) { print("subslice: %s", e.message); }
    // expect: subslice: arena memory was used after arena_reset or arena_destroy
    try { int d[] = new int[8]; copy(d, xs); } catch (error e) { print("%s", e.message); }
    // expect: copy: arena memory was used after arena_reset or arena_destroy
    try { int d[] = new int[8]; copy(xs, d); } catch (error e) { print("%s", e.message); }
    // expect: copy: arena memory was used after arena_reset or arena_destroy
    try { print("%s", string_join(words, ",")); } catch (error e) { print("%s", e.message); }
    // expect: string_join: arena memory was used after arena_reset or arena_destroy
    try { parse_int("5", id); } catch (error e) { print("%s", e.message); }
    // expect: parse_int: arena memory was used after arena_reset or arena_destroy
    try { for (int x : xs) print("%d", x); } catch (error e) { print("for: %s", e.message); }
    // expect: for: arena memory was used after arena_reset or arena_destroy

    // Stale pointers can still be compared and copied.
    Item *copyof = it;
    print("%s %s", copyof == it ? "same" : "different", it != NULL ? "not null" : "null");
    // expect: same not null
    int empty[] = xs[0:0];
    print("%d", empty.len);
    // expect: 0

    // New allocations never reuse a stale pointer's identity.
    Item *fresh = new(arena) Item;
    print("%s %d", fresh == it ? "same" : "different", fresh->id);
    // expect: different 0

    arena_destroy(arena);
    try { print("%d", fresh->id); } catch (error e) { print("destroyed: %s", e.message); }
    // expect: destroyed: arena memory was used after arena_reset or arena_destroy
    try { arena_reset(arena); } catch (error e) { print("%s", e.message); }
    // expect: arena_reset: the arena was destroyed
    try { arena_destroy(arena); } catch (error e) { print("%s", e.message); }
    // expect: arena_destroy: the arena was destroyed
    try { Item *x = new(arena) Item; } catch (error e) { print("%s", e.message); }
    // expect: new: the arena was destroyed

    Arena *none;
    try { int *x = new(none) int; } catch (error e) { print("%s", e.message); }
    // expect: new: the arena is NULL
    try { arena_reset(none); } catch (error e) { print("%s", e.message); }
    // expect: arena_reset: the arena is NULL
    try { Arena *bad = arena_create(-1); } catch (error e) { print("%s", e.message); }
    // expect: arena_create: chunk size -1 is negative
    Arena *a2 = arena_create(0);
    int n = -3;
    try { int ys[] = new(a2) int[n]; } catch (error e) { print("%s", e.message); }
    // expect: new: element count -3 is negative
    arena_destroy(a2);
    return 0;
}
