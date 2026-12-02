// mode: ast
// Literal values are decoded by the lexer.
// expect: Module
// expect:   Let a
// expect:     init: Int 255
// expect:   Let b
// expect:     init: Float 1000.5
// expect:   Let c
// expect:     init: String "tab\there \"q\" \xC3\xA9"
// expect:   Let d
// expect:     init: Char U+263A
// expect:   Let e
// expect:     init: InitList
// expect:       type: TypeArray
// expect:         elem: TypeBuiltin int
// expect:       Int 1
// expect:       Designator x
// expect:         Bool true
// expect:   Let f
// expect:     init: Convert
// expect:       type: TypeNullable
// expect:         TypeBuiltin int
// expect:       value: Null
let a = 0xFF;
let b = 1_000.5;
let c = "tab\there \"q\" \u{e9}";
let d = '\u{263A}';
let e = int[]{1, .x = true};
let f = convert!(int?, null);
