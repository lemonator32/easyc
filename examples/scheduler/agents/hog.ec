// Keeps allocating: its state's memory limit stops it, not the host's malloc.
int main() {
    string pieces[..];
    string s = "x";
    while (true) {
        s = s + s;
        if (s.len > 4096) s = "x";
        array_push(pieces, s);
    }
    return 0;
}
