// mode: check
// Every top-level declaration form from the spec parses without errors.

// 4.1 variables and 3.2 type grammar
let x = 5;
let int y = 5;
let int z;
let int? n;
let const MAX = 100;
export let const VERSION = 1;
let *int p = &x;
let int[10] arr;
let int[] slice = arr[2:5];
let fn int(int, int) op;
let fn(int) callback;
let fn int(int)? maybe_fn;
let const string name = "hi";
let *int[] ptr_to_slice;
let (*int)[] slice_of_ptrs;
let *int? nullable_ptr;
let *(int?) ptr_to_nullable;
let *const Point read_only;
let int[3][4] grid;

// 3.8 struct, union, enum
struct Point { float x; float y; }
union Number { int64 i; double d; }
enum Color { Red, Green = 5, Blue }
enum Empty {}
let Point origin = Point{ .x = 1.0, .y = 2.0 };
let struct { int a; int b; } anon;
let Color c = Color::Red;

// 4.2 functions
fn int add(int a, int b) { return a + b; }
fn greet(string name) { std::print("hi " + name); }
fn f(int a, int b = 0) {}

// 4.3 compile-time if
if const (defined!(HOST_WINDOWS)) {
    fn string sep() { return "\\"; }
} else if const (defined!(HOST_MACOS)) {
    fn string sep() { return "/"; }
} else {
    fn string sep() { return "/"; }
}

// 7 functions as values
let add2 = fn int(int a, int b) { return a + b; };
fn make_counter() {
    let n = 0;
    return fn() { n += 1; return n; };
}
let doubled = std::map(arr, fn(x) { return x * 2; });
let m2 = map::<int, string>;

// 8 methods
struct Vec { float x; float y; }
fn float Vec::length(const self) { return std::sqrt(self.x * self.x + self.y * self.y); }
fn void Vec::scale(self, float k) { self.x *= k; self.y *= k; }
fn void Vec::reset(*self) { *self = Vec{}; }
fn void Vec::peek(*const self) {}
fn Vec Vec::origin() { return Vec{}; }
fn int int::squared(const self) { return self * self; }

// 9 generics
fn T max<T>(T a, T b) { return a > b ? a : b; }
struct Pair<A, B> { A first; B second; }
struct Box<T> { T value; }
fn T Box<T>::get(const self) { return self.value; }
let m = max(1, 2);
let n2 = max::<double>(1.0, 2.5);
let Pair<int, string> pair;
let Pair<int, list<int>> nested;
let q = Pair::<int, string>{ .first = 1, .second = "x" };

// 10 macros
define swap!(a, b) {
    let tmp = a;
    a = b;
    b = tmp;
}
define max_of!(a, b) { ((a) > (b) ? (a) : (b)) }
define repeat!(block body, type T, ident name, expr e) { body; body; }
export define noop!() {}

// 11 namespaces and modules
namespace math::geo {
    struct Point { float x; float y; }
    fn float dist(Point a, Point b) { return 0.0; }
    namespace inner {}
}
using math::geo::dist;
using namespace math::geo;
using enum Color;
using struct Vec;
using d = math::geo::dist;
export namespace exported {}
include!("lib/util");
let util = require!("util");
export fn exported_fn() {}
export struct S {}

// 12 errors
let error made = error{ .message = "bad input", .code = 12 };
