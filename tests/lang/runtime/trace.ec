// An uncaught error reports a stack trace with every active call.
// throws: at inner (

void inner(int x) {
    int a[2];
    a[x] = 1;
}

void outer() {
    inner(5);
}

int main() {
    outer();
    return 0;
}
