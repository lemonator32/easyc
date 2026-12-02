# EasyC Language Specification

*Draft 0.1 · December 1, 2026*

## 1. Overview

EasyC is a mostly statically typed, garbage-collected, interpreted language with C syntax, designed to be embedded in host programs the way Lua and Python are. A source file is parsed, macro-expanded, name-resolved, and type-checked at **load time**, then executed on a bytecode VM at **run time**.

**Goals**

- C-familiar syntax with C’s sharpest edges removed: no preprocessor, no undefined behavior, no unchecked pointers.
- Static types by default, with `any` as an explicit dynamic escape hatch.
- A small, Lua-style, C-friendly embedding API with memory and instruction limits.

**Non-goals**

- Source compatibility with C. EasyC looks like C but is not a superset of it.
- Manual memory management, pointer arithmetic, or inline assembly.

## 2. Lexical Structure

- Source is UTF-8. Comments are `// line` and `/* block */` (block comments do not nest). Semicolons are required where C requires them.
- Identifiers match `[A-Za-z_][A-Za-z0-9_]*`. Macro invocations are an identifier followed by `!`.
- Integer literals: `42`, `0x2A`, `0b101`, `1_000`. Float literals: `3.14`, `1e-3`. Char literals: `'a'` (a Unicode code point). String literals: `"text"` with escapes `\n \t \\ \" \0 \xNN \u{...}`.
- Literals `true`, `false`, and `null`.
- **Reserved words:** `let fn define struct union enum namespace using if else for while do switch case default break continue fallthrough return goto try catch finally throw defer const new self null true false any bool string void`, plus all built-in type names.

## 3. Types

### 3.1 Built-in types

| Type | Meaning |
| --- | --- |
| `bool` | `true` or `false` |
| `int8` `int16` `int32` `int64` | Signed integers |
| `uint8` `uint16` `uint32` `uint64` | Unsigned integers |
| `int` `uint` `long` `ulong` `byte` | Aliases for `int32`, `uint32`, `int64`, `uint64`, `uint8` |
| `float` `double` | IEEE-754 32-bit and 64-bit |
| `char` | A Unicode code point (32-bit) |
| `string` | Immutable UTF-8 text (see 3.7) |
| `any` | A dynamically typed value, including `null` (see 3.9) |
| `void` | No value; only valid as a return type |

### 3.2 Type grammar

Types are self-contained prefix expressions, not C’s inside-out declarators:

```c
let int x = 1;
let *int p = &x;               // pointer to int
let int[10] arr;               // fixed-size array
let int[] slice = arr[2:5];    // slice
let fn int(int, int) op;       // function type
let const string name = "hi";
```

Rules:

- Postfix `[]` binds tightest, then prefix `*` and `const` (which apply to everything to their right), then postfix `?`, which applies to the whole type on its left.
- So `*int[]` is a pointer to a slice, `(*int)[]` is a slice of pointers, `*int?` is a nullable pointer to int, and `*(int?)` is a non-null pointer to a nullable int.
- Parentheses may group any type.
- Function types are `fn ReturnType(ParamTypes)`. Parameter names are optional in type position, and `void` may be omitted for no result: `fn(int)`.

### 3.3 Nullability and zero values

- A type is **non-nullable** unless it ends in `?` or is `any`. Only nullable types (and `any`) can hold `null`.
- A declaration without an initializer gets the type’s **zero value**: `0`, `0.0`, `false`, `'\0'`, `""`, zeroed arrays, zeroed structs and unions, the first member of an enum (see 3.8), and `null` for nullable types and `any`.
- Types with **no zero value** are non-null pointers, non-nullable function types, and structs or arrays containing them. These must be explicitly initialized. `let *int p;` is a load-time error, and a struct with such a member requires every construction to initialize that member.
- **Narrowing:** after a null check, a nullable local or parameter is treated as non-nullable in the guarded region, as long as it is not assigned or captured-and-mutated within it.

```c
let int? x;                 // null
if (x != null) { let int y = x; }   // x narrowed to int
let int z = x ?? 0;
```

### 3.4 Implicit conversions

Implicit conversions are limited to those that cannot lose information:

- Widening within the same signedness (`int8` to `int32`), unsigned to a wider signed type, and any integer of 32 bits or fewer to `double`; `float` to `double`.
- `T` to `T?`, and any value to `any`.
- An integer literal converts to any integer type that can represent it, or it is a load-time error.

Everything else needs `convert!`. Mixed signed/unsigned arithmetic is an error without an explicit conversion. Conditions in `if`, `while`, `for`, `?:`, `&&`, `||`, and `!` must be `bool`; there is no integer or pointer truthiness.

### 3.5 Pointers and references

- `*T` is a **managed, non-null pointer**. It keeps its target alive and may point to a variable, a struct member, or an array element. `&x` takes the address of an lvalue. `*p` dereferences.
- `*T?` may be null. There is **no pointer arithmetic**, no pointer-to-integer casts, and no `->`: the `.` operator auto-dereferences pointers.
- `*const T` is a pointer through which the target cannot be modified.
- Taking the address of a local, or capturing it in a closure, promotes it to the heap, so pointers to locals are always safe to return.
- **References** exist only as method receivers (section 8). They are non-null, cannot be reseated, and cannot be stored or returned.

### 3.6 Arrays, slices, lists, and maps

- `T[N]` is a fixed-size **value** type (copied on assignment). `N` must be a constant expression.
- `T[]` is a **slice**: a bounds-checked view of (pointer, offset, length) over an array or heap buffer. It has `.len` and is indexed with `s[i]` or sub-sliced with `s[a:b]`. Indexing out of range throws an `error`.
- `new T[n]` allocates a zeroed heap buffer and returns a `T[]`.
- The standard library provides the generic types `list<T>` (growable array) and `map<K, V>` (hash map). Both are reference types with methods (`push`, `pop`, `len`, `get`, `set`, `has`, `remove`) and support `[]` indexing.
- Initializers use C-style braces with the type given by context or an explicit prefix: `let int[3] a = {1, 2, 3};` and `let auto = int[]{1, 2, 3};`.

### 3.7 Strings

- `string` is an immutable, length-carrying UTF-8 byte sequence, not null-terminated. It is a value-like type: `==` compares contents, and `+` concatenates.
- `s.len` is the length in bytes. `s[i]` yields a `byte`. Slicing `s[a:b]` yields a `string`. Unicode iteration is through `std::string` functions or `for (let char c : s)`.
- The zero value is `""`. Mutable text is built with `std::StringBuilder`.

### 3.8 struct, union, enum

```c
struct Point { float x; float y; }

union Number { int64 i; double d; }

enum Color { Red, Green = 5, Blue }

let Point p = Point{ .x = 1.0, .y = 2.0 };
let struct { int a; int b; } anon;       // anonymous type in a declaration
```

- Types are declared as blocks with no `typedef` and no trailing `;`. Members are `type name;`.
- **Structs are value types**: assignment, argument passing, and return copy them. Share with `*Point`. Structs whose members are all plain data (numbers, `bool`, `char`, arrays of those, and nested plain structs) have **C-compatible layout** (declaration order, natural alignment), so hosts can share them directly.
- **Unions** are restricted to plain-data members and are zero-filled before every write, so no stale bits are readable. Reading a member other than the last one written reinterprets the bytes and is well-defined for plain data.
- **Enums** are collected into a namespace: `Color::Red`. The zero value is the member whose value is `0`; if none exists, the type has no zero value. Where the enum type can be inferred, `::Member` may be used: `value == ::Red`, `case ::Green:`. Enums convert to and from integers only through `convert!`.
- `==` is defined for plain-data structs (member-wise), enums, pointers (by identity), and strings (by content). Other types do not support it unless a method defines it.

### 3.9 `any`

`any` holds any value, including `null`, and carries its runtime type.

- Assigning any value to `any` boxes it (value types are copied in).
- On `any` values, operators, member access, indexing, and calls are resolved dynamically and throw an `error` on mismatch. Arithmetic follows the same promotion rules as static types.
- Getting a typed value back requires `convert!(T, v)`, which throws on mismatch, or `convert!(T?, v)`, which yields `null`. `typeof!(v)` returns a type name as a `string`, and `is!(T, v)` yields a `bool`.
- Results of operations on `any` are themselves `any`.

## 4. Declarations

The top level of a file contains **declarations only**: `let`, `fn`, types, `namespace`, `using`, `define`, `include!`, `require!`, and `if const`. Code runs from `fn main()`.

### 4.1 Variables

```c
let x = 5;               // inferred (int)
let int y = 5;
let int z;               // zero value
let int? n;              // null
let const MAX = 100;     // constant (usable in array sizes and if const)
```

`let` accepts either `name = expr` (inferred type) or `type name` followed by `=` or `;`. Type position is only parsed where a declaration is expected, so `a * b;` is never ambiguous. Global initializers may be arbitrary expressions and run once per file, in textual order, when the file is first loaded.

### 4.2 Functions

```c
fn int add(int a, int b) { return a + b; }
fn greet(string name) { std::print("hi " + name); }   // return type inferred
```

- The return type may be omitted and is inferred; all `return` statements must unify to one type, and with no `return` value it is `void`.
- Parameters are `type name` separated by commas. Default parameter values are allowed after required ones: `fn f(int a, int b = 0)`.
- Top-level functions are visible throughout their file regardless of order.
- Function names are not overloaded.

### 4.3 Compile-time `if`

`if const (cond) { ... } else { ... }` is evaluated at load time and may appear at top level or in a function body. `cond` must be a constant expression: literals, `let const` values, host-supplied constants, and `defined!(name)`. The untaken branch is **parsed but not resolved or type-checked**, so it may reference names that do not exist on the current platform.

```c
if const (defined!(HOST_WINDOWS)) {
    fn string sep() { return "\\"; }
} else {
    fn string sep() { return "/"; }
}
```

## 5. Expressions

Operators and precedence follow C, with these differences:

- No comma operator. Assignment may be used as an expression but not directly as a condition.
- Added: `??` (null coalescing), `?.` (null-propagating member access or call), and `s[a:b]` slicing.
- `new T` allocates a zero-initialized `T` and returns `*T`; `new T{ ... }` initializes it. `new T[n]` returns `T[]`.
- Integer overflow, division by zero, out-of-range shifts, and failed conversions throw an `error`. Wrapping arithmetic is available as `std::wrapping_add` and similar.
- Floating-point follows IEEE-754 (no exception on NaN or infinity).
- Evaluation order is left to right for operands and arguments.

### 5.1 `convert!`

`convert!(type, value)` replaces C casts.

- **Numeric:** narrowing that does not fit throws. `float` or `double` to integer truncates toward zero and throws on NaN or out-of-range values.
- **To `string`:** numbers, `bool`, and `char` format to text. Parsing text into numbers is `std::parse_int` and `std::parse_double`, which return nullable results.
- **Nullable to non-nullable:** throws if the value is `null`.
- **`any` to `T`:** checked; throws on mismatch.
- **Nullable targets (`T?`):** failure yields `null` instead of throwing.
- **Enum and integer:** allowed in both directions; a value with no matching member is an error.
- **Unrelated types:** a load-time error.

### 5.2 Built-in macros

`convert!`, `include!`, `require!`, `typeof!`, `is!`, `sizeof!` (plain-data types only), `defined!`, `assert!(cond, msg?)`, `unwrap!(x)` (throws if null), `file!()`, and `line!()`.

## 6. Statements

C’s `if`, `else`, `while`, `do/while`, `for`, `return`, `break`, `continue`, and blocks are unchanged, with these additions.

- **`for` bindings are per-iteration**, so closures capture a distinct variable each time around.
- **`for (let T x : expr)`** iterates over arrays, slices, `list`, strings (as `char`), and `map` (as key/value structs). It also accepts an iterator function of type `fn T?()`, ending when it returns `null`.
- **Labels:** `outer: for (...) { ... break outer; }`. `continue label;` also works.

### 6.1 `switch`

```c
switch (color) {
    case ::Red:
    case ::Green:       // stacked labels share a body
        handle();
        break;
    case ::Blue, ::Other:   // comma form
        fallthrough;
    default:
        other();
        break;
}
```

- Every non-empty case body must end in `break`, `fallthrough`, `return`, `continue`, `throw`, or `goto`. Otherwise it is a load-time error.
- `break` inside a `switch` exits the switch only; use a labeled break to exit an enclosing loop.
- A `switch` over an enum with no `default` must cover every member.
- Cases may switch on integers, `char`, enums, and strings.

### 6.2 `goto`

`goto label;` may only jump within the same function. It may not jump into a block, past a `let` initialization into its scope, or into a `try`. Jumping out of `try`, `defer` scopes, or nested blocks is allowed and runs the intervening cleanup.

### 6.3 `defer`

`defer stmt;` schedules `stmt` to run when the enclosing function exits, in last-in-first-out order, whether by return or by error.

## 7. Functions as Values

Functions are first-class. Anonymous functions use `fn` without a name:

```c
let add = fn int(int a, int b) { return a + b; };

fn make_counter() {
    let n = 0;
    return fn() { n += 1; return n; };
}

let doubled = std::map(arr, fn(x) { return x * 2; });   // param types inferred
```

- In expression position, `fn` followed by `(` or a type is anonymous. In declaration position, `fn` followed by a name is a named function.
- **Parameter types may be omitted only** in an anonymous function whose expected type is known from context.
- **Capture is by reference.** Captured locals live on the heap and are shared between the closure and its creator. Capturing a struct captures the variable, not a copy.
- Named functions may be declared inside function bodies and may refer to themselves.
- Function values compare by identity. Nullable function types are written `fn int(int)?`.
- Proper tail calls are guaranteed: `return f(x);` does not grow the call stack.
- `Type::method` is an ordinary function value. `obj.method` without a call produces a **bound closure** that aliases `obj` (the variable is promoted as in 3.5).
- A generic function used as a value needs a concrete instantiation: `let f = map::<int, string>;`, or inference from the target type.

## 8. Methods

Methods are declared outside the type with a qualified name:

```c
struct Vec { float x; float y; }

fn float Vec::length(const self) { return std::sqrt(self.x * self.x + self.y * self.y); }
fn void Vec::scale(self, float k) { self.x *= k; self.y *= k; }
fn void Vec::reset(*self) { *self = Vec{}; }
fn Vec Vec::origin() { return Vec{}; }        // static: no self
```

| First parameter | Receiver |
| --- | --- |
| `self` | Mutable reference |
| `const self` | Immutable reference |
| `*self` | Mutable pointer |
| `*const self` | Pointer to const |
| (none) | Static method |

- `object.method(args)` is exactly `Type::method(object, args)`. The compiler takes the address of an lvalue or dereferences a pointer as needed to match the receiver.
- Methods may be added to any type, including built-ins (`fn int int::squared(const self)`), from any file. A method name that collides with a member of the type is a load-time error. Two methods of the same name on the same type are also an error.
- Generic types declare methods with their parameters: `fn T Box<T>::get(const self)`.
- `using struct Name;` brings `Name`’s methods into scope as plain function names. `using Name::method;` imports one.

## 9. Generics

```c
fn T max<T>(T a, T b) { return a > b ? a : b; }
struct Pair<A, B> { A first; B second; }

let m = max(1, 2);                   // inferred
let n = max::<double>(1.0, 2.5);     // explicit: ::<> in expressions
let Pair<int, string> p;             // no :: needed in type position
let q = Pair::<int, string>{ .first = 1, .second = "x" };
```

- Generic parameters may be omitted at call sites when inferable. Explicit arguments in expressions use `::<...>`.
- Generics are **instantiated at load time** (monomorphized) and type-checked at each instantiation. Errors name the instantiation. Constraint syntax is reserved for a future version.
- Anonymous functions cannot be generic.

## 10. Macros

```c
define swap!(a, b) {
    let tmp = a;
    a = b;
    b = tmp;
}

define max_of!(a, b) { ((a) > (b) ? (a) : (b)) }

swap!(x, y);
```

- Macros are **AST-based and hygienic**. Arguments are parsed as syntax trees and substituted as units, so no parenthesization tricks are needed, and names the macro introduces (`tmp` above) cannot collide with the caller’s names.
- Parameters are expressions by default. A kind may be annotated: `type T`, `ident name`, `block body`, `expr e`.
- The body is a template. A body that is a single expression is an expression macro; otherwise it expands to statements or declarations, depending on the call site.
- Macros are collected before expansion, so definition order does not matter. Expansion depth is limited (default 256).
- Macros may be exported from a file like any other declaration.

## 11. Namespaces and Modules

### 11.1 Namespaces

```c
namespace math::geo {
    struct Point { float x; float y; }
    fn float dist(Point a, Point b) { ... }
}

using math::geo::dist;            // one member
using namespace math::geo;        // wildcard
using enum Color;                 // enum members as bare names
using struct Vec;                 // type’s methods as functions
using d = math::geo::dist;        // alias
```

Namespaces nest and may be reopened. `using` is block-scoped, so a wildcard import inside a function does not leak outward. Ambiguous names from two wildcards are an error only when the name is used. The `::` operator resolves, in order: namespace member, enum member, then type method.

### 11.2 Files, `export`, `include!`, `require!`

- Each file is a module. Declarations are **private unless marked `export`**: `export fn f() {}`, `export struct S {}`, `export let const X = 1;`, `export define m!() {}`, `export namespace n {}`.
- `include!("path");` imports all exports of a file into the current scope, like `using namespace`.
- `let name = require!("path");` binds `name` to the file’s exports as a **static namespace alias**, used as `name::member`. It may only appear at top level or in a top-level `if const`.
- Paths must be string literals. They resolve relative to the importing file, then through host-configured search paths, with a default `.ec` extension. The host may replace the loader entirely (for virtual file systems or sandboxing).
- **Each file loads once**, keyed by its canonical identifier. Every import of it shares the same exports and the same global state. Its global initializers run at first load, after the initializers of the files it imports.
- **Circular imports** are allowed. Declarations are collected before any initializer runs, so functions and types can refer to each other. If an initializer reads a global of a file in the cycle that has not been initialized yet, it throws an `error`.
- `fn main()` is invoked only for the entry file. Imported files’ `main` functions are never run, and the host may call any exported function.

## 12. Errors

```c
try {
    let n = convert!(int, risky());
} catch (error e) {
    std::print(e.message);
} finally {
    cleanup();
}

throw error{ .message = "bad input", .code = 12 };
```

- The built-in `struct error { string message; int code; string trace; any data; }`
