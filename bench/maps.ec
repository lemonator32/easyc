// Maps: integer keys (insert, look up, update, remove, iterate) and string
// keys (counting words). The results do not depend on iteration order, so
// the ports in compare/ can use their languages' own tables.

int main() {
    long sq[int];
    for (int i = 0; i < 200000; i++) sq[i * 7] = i;
    long sum = 0;
    for (int round = 0; round < 20; round++) {
        for (int i = 0; i < 200000; i++) sum += sq[i * 7];
    }
    for (int i = 0; i < 200000; i += 4) sq[i * 7] += 1;
    for (int i = 0; i < 200000; i += 2) map_remove(sq, i * 7);
    for (int k : sq) sum += sq[k];
    print("%d %d", sq.len, sum);

    string words[..];
    for (int i = 0; i < 1000; i++) array_push(words, format("word%d", i));
    int counts[string];
    for (int i = 0; i < 1500000; i++) {
        string w = words[(i * 31 + i / 1000) % 1000];
        if (!map_has(counts, w)) counts[w] = 0;
        counts[w]++;
    }
    long weighted = 0;
    for (string w : counts) weighted += counts[w] * w.len;
    print("%d %d", counts.len, weighted);
    return 0;
}

// output: 100000 409998000000
// output: 1000 10335000
