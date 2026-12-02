// mode: check
// Each error is reported once and parsing resumes at the next statement.
// error: 11:17 expected ';' after the return value
// error: 14:5 'else' without a matching 'if'
// error: 15:9 assignment cannot be used directly as a condition
// error: 16:13 expected an expression, found ';'
// error: 17:11 expected ';' after the expression, found 'y'
// error: 18:5 'case' outside of a switch
// error: 21:1 expected a declaration (statements belong inside 'fn main()'), found 'print'
fn int main() {
    return 1 + 2
}
fn g() {
    else {}
    if (x = 1) {}
    let a = ;
    foo() y;
    case 1: break;
    let fine = 1;
}
print("hi");
fn h() {}
