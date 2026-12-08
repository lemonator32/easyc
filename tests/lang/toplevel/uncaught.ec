// An uncaught error in top-level code stops the program.
// throws: index 5 is out of range for an array of length 3

int xs[3] = { 1, 2, 3 };
int i = 5;
print("before");                    // expect: before
print("%d", xs[i]);
print("never");
