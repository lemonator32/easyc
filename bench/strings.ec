// Strings and the collector: building, concatenating and comparing.
int main() {
    StringBuilder sb;
    int matches = 0;
    for (int i = 0; i < 1000000; i++) {
        string s = "item-" + to_string(i % 1000);
        if (s == "item-500") matches++;
        sb_append(&sb, s);
        if (sb_len(&sb) > 10000) sb_clear(&sb);
    }
    print("%d %d", matches, sb_len(&sb));
    return 0;
}

// output: 1000 7848
