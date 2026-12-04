// switch on integers, chars, enums and strings; stacked labels; fallthrough.

enum Color { RED, GREEN = 5, BLUE };

string name(Color c) {
    switch (c) {
    case RED: return "red";
    case GREEN: return "green";
    case BLUE: return "blue";
    }
}

int score(int n) {
    int s = 0;
    switch (n) {
    case 1:
    case 2:
        s = 10;
        break;
    case 3:
        s = 30;
        fallthrough;
    case 4:
        s += 1;
        break;
    default:
        s = -1;
        break;
    }
    return s;
}

string kind(char c) {
    switch (c) {
    case 'a': case 'e': case 'i': case 'o': case 'u':
        return "vowel";
    default:
        return "other";
    }
}

int command(string cmd) {
    switch (cmd) {
    case "start": return 1;
    case "stop": return 2;
    default: return 0;
    }
}

int main() {
    print("%s %s %s", name(RED), name(GREEN), name(BLUE));       // expect: red green blue
    print("%d %d %d %d %d", score(1), score(2), score(3), score(4), score(9));
    // expect: 10 10 31 1 -1
    print("%s %s", kind('e'), kind('z'));                        // expect: vowel other
    print("%d %d %d", command("start"), command("stop"), command("jump"));   // expect: 1 2 0
    int hits = 0;
    for (int i = 0; i < 6; i++) {
        switch (i % 3) {
        case 0:
            continue;
        default:
            hits++;
            break;
        }
    }
    print("%d", hits);   // expect: 4
    return 0;
}
