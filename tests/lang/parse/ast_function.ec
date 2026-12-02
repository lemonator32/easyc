// mode: ast
// expect: Module
// expect:   FnDecl main
// expect:     ret: TypeBuiltin int
// expect:     body: Block
// expect:       Let x
// expect:         init: Int 42
// expect:       If
// expect:         cond: Binary >
// expect:           Path
// expect:             Segment x
// expect:           Int 0
// expect:         then: Return
// expect:           Path
// expect:             Segment x
// expect:       Return
// expect:         Unary -
// expect:           Int 1
fn int main() {
    let x = 42;
    if (x > 0) return x;
    return -1;
}
