// Dynamic arrays inside structs and structs inside dynamic arrays.

struct Team {
    string name;
    string members[..];
};

int main() {
    Team teams[..];
    Team red = { .name = "red" };
    array_push(red.members, "ann");
    array_push(red.members, "bo");
    array_push(teams, red);

    Team blue;                         // zero value: an empty (but usable) dynamic array
    blue.name = "blue";
    array_push(blue.members, "cy");
    array_push(teams, blue);

    array_push(teams[0].members, "di");   // the struct copy shares the member array
    print("%d %d", red.members.len, teams[0].members.len);   // expect: 3 3

    for (Team t : teams) {
        string line = t.name + ":";
        for (string m : t.members) { line = line + " " + m; }
        print("%s", line);
    }
    // expect: red: ann bo di
    // expect: blue: cy
    return 0;
}
