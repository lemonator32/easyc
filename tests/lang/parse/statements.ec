// mode: check
// Every statement and expression form parses without errors.

fn int main() {
    // 3.3 nullability
    let int? x;
    if (x != null) { let int y = x; }
    let int z = x ?? 0;

    // literals and initializers
    let a = int[]{1, 2, 3};
    let int[3] b = {1, 2, 3};
    let pts = Point[]{ {.x = 1.0}, {.x = 2.0} };
    let fixed = Point[2]{};
    let big = 0x7FFF_FFFF + 0b1010 + 1_000;
    let fl = 1.5e-3;
    let ch = 'a';
    let esc = "tab\tnewline\n\u{1F600}";

    // indexing and slicing
    let s1 = arr[1:];
    let s2 = arr[:2];
    let s3 = arr[:];
    let el = arr[i + 1];

    // new
    let pp = new Point;
    let pq = new Point{ .x = 1.0 };
    let buf = new int[10];

    // built-in macros
    let c = convert!(int, 3.5);
    let cn = convert!(int?, v);
    let ok = is!(string, v);
    let tn = typeof!(v);
    let sz = sizeof!(Point);
    assert!(z == 0, "message");
    assert!(true);
    let u = unwrap!(x);
    let file = file!();
    let line = line!();
    let dd = defined!(HOST_LINUX);

    // user macros
    swap!(a, b);
    let mx = max_of!(1 + 2, f(3, [4, 5]));

    // member access and calls
    let o = obj?.field;
    let r = obj?.method(1)?.next;
    let bound = obj.method;
    let gen = make::<int>(1);
    let deep = a.b.c[0].d();
    let enum_short = ::Red;

    // operators
    i++; i--; ++i; --i;
    -x; +x; !flag; ~bits; &x; *p;
    x += 1; x -= 1; x *= 2; x /= 2; x %= 2;
    x &= 1; x |= 1; x ^= 1; x <<= 1; x >>= 1;
    let cmp = a < b && b <= c || c > d && d >= e;
    let bits2 = a & b | c ^ d << 2 >> 1;
    let t = a ? b : c ? d : e;
    let chained = p = q = 0;
    if ((x = next()) != null) {}

    // loops
    while (i < 10) { i++; }
    do { i--; } while (i > 0);
    for (let i = 0; i < 10; i++) { continue; }
    for (i = 0; i < 10; i += 1) {}
    for (;;) { break; }
    for (let int v : arr) {}
    for (let item : items) {}
    outer: for (let i = 0; i < 3; i++) {
        for (let j = 0; j < 3; j++) {
            if (j == 1) continue outer;
            break outer;
        }
    }

    // 6.1 switch
    switch (color) {
        case ::Red:
        case ::Green:
            handle();
            break;
        case ::Blue, ::Other:
            fallthrough;
        default:
            other();
            break;
    }
    switch (name) {
        case "a": return 1;
        default: {}
    }

    // 12 errors, 6.3 defer, 6.2 goto
    try {
        let n = convert!(int, risky());
    } catch (error e) {
        std::print(e.message);
    } finally {
        cleanup();
    }
    try { risky(); } finally {}
    throw error{ .message = "bad input", .code = 12 };
    defer cleanup();
    defer { a(); b(); }
    goto done;
done:
    if const (defined!(DEBUG)) { log(); } else { quiet(); }

    // local declarations
    fn int helper(int k) { return k == 0 ? 0 : helper(k - 1); }
    using namespace std;
    using std::print;

    { nested(); }
    ;
    if (a) b(); else if (c) d(); else e();
    return 0;
}
