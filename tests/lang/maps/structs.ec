// Struct values are updated in place; maps inside structs and on the heap.

struct Player { string name; int hp; int scores[3]; };
struct Node { string name; Node *kids[string]; };
struct Holder { int m[string]; };

Holder global_holder;
int global_map[int];

int main() {
    Player players[int];
    players[7] = Player{ .name = "ann", .hp = 10 };
    players[7].hp -= 3;
    players[7].hp++;
    players[7].scores[1] = 5;
    players[7].scores[1] += 2;
    players[7].name = players[7].name + "!";
    Player copy = players[7];
    copy.hp = 0;                                    // a copy, not the entry
    print("%s %d %d", players[7].name, players[7].hp, players[7].scores[1]); // expect: ann! 8 7

    // The right side runs before the entry is looked up, so it may change the map.
    players[1] = Player{ .name = "bo" };
    players[1].hp = map_remove(players, 7) ? 1 : 2;
    print("%d %d", players.len, players[1].hp);     // expect: 1 1

    global_holder.m["x"] = 1;
    global_map[3] = 4;
    print("%d %d", global_holder.m["x"], global_map[3]); // expect: 1 4

    Holder hs[..];
    for (int i = 0; i < 3; i++) {
        Holder h;                                   // each one gets its own map
        h.m[format("k%d", i)] = i;
        array_push(hs, h);
    }
    print("%d %d", hs[2].m["k2"], hs[0].m.len);     // expect: 2 1

    Holder *hp = new Holder;
    hp->m["a"] = 5;
    print("%d", hp->m["a"]);                        // expect: 5

    Arena *ar = arena_create(0);
    Holder *ah = new(ar) Holder;
    ah->m["b"] = 6;
    print("%d", ah->m["b"]);                        // expect: 6
    arena_destroy(ar);

    Node *root = new Node;
    root->name = "root";
    for (int i = 0; i < 3; i++) {
        Node *n = new Node;
        n->name = format("n%d", i);
        root->kids[n->name] = n;
    }
    root->kids["n1"]->kids["leaf"] = new Node;
    print("%d %d", root->kids.len, root->kids["n1"]->kids.len); // expect: 3 1
    return 0;
}
