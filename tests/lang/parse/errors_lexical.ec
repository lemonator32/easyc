// mode: check
// Lexical errors are reported by the lexer; the parser stays quiet about
// the resulting invalid tokens.
// error: 9:13 unterminated string literal
// error: 10:14 unknown escape sequence '\q'
// error: 11:15 invalid suffix 'px' on number
// error: 12:13 unexpected character '$'
fn main() {
    let a = "abc;
    let b = "\q";
    let c = 12px;
    let d = $;
    let e = 1;
}
