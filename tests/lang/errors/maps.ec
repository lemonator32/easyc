// Misusing maps is a load-time error.

struct P { int hp; int arr[3]; };
struct S { int x; };
typedef int M[string];
void take(int s[]) {}

int main() {
    P ps[int];
    int *p = &ps[1].hp;              // error: 10:14 cannot take an address inside a map entry
    int s[] = ps[1].arr[0:2];        // error: 11:15 cannot slice an array inside a map entry
    take(ps[1].arr);                 // error: 12:10 cannot use an array as a slice inside a map entry
    double d[double];                // error: 13:14 'double' cannot be a map key: NaN is not equal to itself
    int q[int *];                    // error: 14:11 'int *' cannot be a map key: a map keyed by pointers
    int r[S];                        // error: 15:11 'S' cannot be a map key (keys may be integers
    M mm[int];                       // error: 16:9 a map's values cannot be arrays or maps
    M *pm;                           // error: 17:7 pointers to maps are not supported
    int a[string];
    int b[string];
    bool same = a == b;              // error: 20:17 operator '==' cannot be applied to 'int[string]'
    int c[string] = {1};             // error: 21:21 a map cannot be initialized with a brace list
    for (long k : a) {}              // error: 22:10 loop variable has type 'long' but the keys are 'string'
    a[3] = 1;                        // error: 23:7 as a map key
    bool f = false;
    map_get(a, "x", &f);             // error: 25:21 map_get needs a pointer to the map's value type 'int'
    map_has(ps, "x");                // error: 26:17 cannot convert 'string' to 'int' as a map key
    map_clear(ps[1].arr);            // error: 27:15 'map_clear' needs a map
    a.size = 2;                      // error: 28:7 'int[string]' has no member named 'size'
    a.len = 2;                       // error: 29:5 cannot assign to '.len' (add and remove keys
    return 0;
}
