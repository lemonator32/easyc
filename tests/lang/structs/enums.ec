// Enums: global members, explicit values, casts, zero values.

enum Direction { NORTH, EAST, SOUTH, WEST };
enum Level { LOW = 1, MID = 5, HIGH };

struct Robot {
    Direction facing;
    Level power;
};

Direction turn_right(Direction d) {
    return (Direction)(((int)d + 1) % 4);
}

int main() {
    Direction d = WEST;
    print("%d", (int)turn_right(d));      // expect: 0
    print("%d %d %d", (int)LOW, (int)MID, (int)HIGH);   // expect: 1 5 6
    Robot r;
    print("%d %d", (int)r.facing, (int)r.power);        // expect: 0 1
    Level l;
    print("%d", (int)l);                                // expect: 1
    print("%s %s", d == WEST, d != EAST);               // expect: true true
    byte raw = 6;
    Level from_byte = (Level)raw;
    print("%s", from_byte == HIGH);                     // expect: true
    return 0;
}
