// Global structs, arrays and dynamic arrays (zero values need allocation).

struct Inventory {
    string owner;
    int counts[4];
    string items[..];
};

Inventory inv;
Inventory backups[2];
int history[..];
int grid[3];

void record(int v) {
    array_push(history, v);
}

int main() {
    inv.owner = "ann";
    array_push(inv.items, "sword");
    inv.counts[2] = 5;
    int k = 2;
    inv.counts[k] += 1;
    backups[1] = inv;
    array_push(backups[0].items, "shield");
    record(4);
    record(2);
    grid[k] = history[0] * history[1];
    print("%s %d %d", inv.owner, inv.counts[2], inv.items.len);           // expect: ann 6 1
    print("%s %d %d", backups[1].owner, backups[1].items.len, backups[0].items.len);   // expect: ann 1 1
    print("%d %d", history.len, grid[2]);                                 // expect: 2 8
    return 0;
}
