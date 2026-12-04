// goto: forward and backward jumps, leaving blocks runs their defers.

int main() {
    int i = 0;
again:
    i++;
    if (i < 3) goto again;
    print("i = %d", i);                 // expect: i = 3

    string s = "";
    for (int a = 0; a < 3; a++) {
        for (int b = 0; b < 3; b++) {
            defer s = s + ".";
            if (a * b == 2) goto found;
            s = s + to_string(a) + to_string(b);
        }
    }
found:
    print("%s", s);                     // expect: 00.01.02.10.11..

    int n = 0;
    {
        defer n += 100;
        n++;
        if (n > 0) goto out;
        n = -1;
    }
out:
    print("n = %d", n);                 // expect: n = 101

    // A backward goto runs the defers registered after its label.
    string t = "";
    int k = 0;
    {
    top:
        k++;
        defer t = t + to_string(k);
        if (k < 3) goto top;
    }
    print("%s", t);                     // expect: 123
    return 0;
}
