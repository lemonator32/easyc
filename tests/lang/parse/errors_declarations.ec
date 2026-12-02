// mode: check
// error: 10:17 declare one field per line
// error: 11:20 type declarations do not end with ';'
// error: 12:5 'x' needs a type or an initializer
// error: 13:4 expected a function name (anonymous functions are expressions)
// error: 14:13 'self' must be the first parameter
// error: 15:13 unknown macro parameter kind 'foo'
// error: 17:14 EasyC has no '->'
// error: 18:13 require! may only initialize a top-level 'let'
struct A { int a, b; }
struct B { int a; };
let x;
fn (int a) {}
fn f(int a, self) {}
define bad!(foo x) {}
fn g() {
    let v = p->x;
    let r = require!("m");
}
