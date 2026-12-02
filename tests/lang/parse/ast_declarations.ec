// mode: ast
// expect: Module
// expect:   Struct Point export
// expect:     fields:
// expect:       Field x
// expect:         type: TypeBuiltin float
// expect:   Enum Color
// expect:     EnumMember Red
// expect:     EnumMember Green
// expect:       value: Int 5
// expect:   Define twice "e + e"
// expect:     params:
// expect:       MacroParam expr e
// expect:   Namespace
// expect:     path: TypePath
// expect:       Segment a
// expect:       Segment b
// expect:     Let K const
// expect:       init: MacroCall twice
// expect:         MacroArg "1"
// expect:         MacroArg "f(2, 3)"
// expect:   Using alias alias
// expect:     path: TypePath
// expect:       Segment a
// expect:       Segment b
// expect:       Segment K
// expect:   FnDecl get
// expect:     receiver: TypePath
// expect:       Segment Point
// expect:     ret: TypeBuiltin int
// expect:     body: Block
// expect:       Return
// expect:         Member x
// expect:           Self
// expect:     params:
// expect:       Param const self
// expect:     generics:
// expect:       GenericParam T
export struct Point { float x; }
enum Color { Red, Green = 5 }
define twice!(expr e) { e + e }
namespace a::b { let const K = twice!(1, f(2, 3)); }
using alias = a::b::K;
fn int Point::get<T>(const self) { return self.x; }
