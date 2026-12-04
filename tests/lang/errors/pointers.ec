// Misuse of pointers, slices, NULL and new.

struct P { int x; };

int main() {
    int a = 1;
    const int c = 2;
    int *p = &a;
    const int *cp = &a;
    int arr[3];
    p + 1;                   // error: 11:5 pointer arithmetic is not supported; use an array or slice index instead
    *cp = 3;                 // error: 12:5 cannot assign to a value through a pointer to const
    int *q = cp;             // error: 13:14 cannot convert 'const int *' to 'int *' in the initialization of 'q' (the pointer is to const data)
    int bad = NULL;          // error: 14:15 cannot convert 'NULL' to 'int' in the initialization of 'bad' (NULL can only be used with pointers)
    auto n = NULL;           // error: 15:14 cannot infer a type from NULL; write the pointer type
    p[0] = 1;                // error: 16:5 cannot index a value of type 'int *' (pointers cannot be indexed; use a slice T name[])
    &5;                      // error: 17:5 cannot take the address of this expression (it is not a variable, member or element)
    &c;                      // error: 18:5 cannot take the address of constant 'c'
    P v;
    v->x = 1;                // error: 20:5 '->' needs a pointer, but this is 'P'; use '.' to access members of a struct value
    P *pp = &v;
    pp.x = 1;                // error: 22:5 'pp' is a pointer; use '->' to access members through it
    int x = pp;              // error: 23:13 cannot convert 'P *' to 'int' in the initialization of 'x'
    int *arrp = &arr;        // error: 24:17 cannot take the address of an array ('int[3]'); pass it as a slice (T name[]) instead
    int s[] = new int[-1];   // error: 25:23 element count -1 is negative
    const int ro[] = arr;
    int rw[] = ro;           // error: 27:16 cannot convert 'const int[]' to 'int[]' in the initialization of 'rw' (the slice is of const elements)
    return 0;
}
