// Structs are value types: copied on assignment, argument passing and return.

struct Vec2 {
    double x;
    double y;
};

struct Player {
    string name;
    int health;
    int max_health;
    Vec2 pos;
};

Vec2 add(Vec2 a, Vec2 b) {
    return Vec2{ .x = a.x + b.x, .y = a.y + b.y };
}

Player damaged(Player p, int amount) {
    p.health -= amount;
    if (p.health < 0) { p.health = 0; }
    return p;
}

int main() {
    Player player = { .name = "Alice", .health = 100, .max_health = 100 };
    Player hurt = damaged(player, 30);
    print("%s %d %d", player.name, player.health, hurt.health);   // expect: Alice 100 70

    Player copy = hurt;
    copy.name = "Bob";
    copy.pos.x = 2.5;
    print("%s %s %g %g", hurt.name, copy.name, hurt.pos.x, copy.pos.x);   // expect: Alice Bob 0 2.5

    Vec2 v = add(Vec2{1.0, 2.0}, Vec2{ .y = 10.0 });
    print("%g %g", v.x, v.y);                                     // expect: 1 12

    Player blank;
    print("[%s] %d %g", blank.name, blank.health, blank.pos.y);   // expect: [] 0 0

    Vec2 a = {1.0, 2.0};
    Vec2 b = {1.0, 2.0};
    print("%s %s", a == b, a != add(b, Vec2{}));                  // expect: true false
    b.y = -2.0;
    print("%s", a == b);                                          // expect: false

    player.pos = Vec2{3.0, 4.0};
    player.pos.y += 1.0;
    print("%g %g", player.pos.x, player.pos.y);                   // expect: 3 5
    return 0;
}
