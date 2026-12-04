// throws: the map changed while one of its entries was being updated
// The index of an array in an entry is evaluated after the entry is looked
// up; clearing the map there leaves the lookup's location stale.
struct P { int arr[3]; };
P ps[int];

int clear_all() {
    map_clear(ps);
    return 0;
}

int main() {
    ps[1] = P{};
    ps[1].arr[clear_all()] = 5;
    return 0;
}
