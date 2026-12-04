# EasyC Language Specification

*Draft 0.3 · December 2, 2026*

## 1. Overview

EasyC is an early-stage language design and interpreter project. The interpreter is not yet functional, so this document describes a proposal rather than a working implementation. EasyC is intended to be a small, statically typed, **C-inspired scripting language** for native applications, with traditional C-style syntax, automatic memory management by default, explicit control where it is needed, checked operations, and a first-class C embedding API. A source file is proposed to be parsed, name-resolved, and type-checked at **load time**, then executed on a bytecode VM at **run time**.

EasyC is C-inspired, not C-compatible. Its intended points of familiarity are:

- C-style declarations (`int f(int a)`, `Player *p`), expressions, operators, and control flow
- Structs, enums, explicit types, and pointer syntax (`*`, `&`, `->`)
- Function pointers
- A C embedding interface

Its semantics differ substantially from C: memory is garbage-collected, pointers and arrays are bounds- and null-checked, there is no pointer arithmetic, and conversions and arithmetic are checked. C-like syntax does not imply C-like behavior. This specification does not claim source compatibility or that EasyC preserves C's programming model.

### 1.1 Purpose and principles

**Primary purpose:** extend native applications with approachable, familiar scripting. **Secondary purpose:** education, experimentation, and small standalone programs.

1. **Familiarity over novelty.** Prefer recognizable C syntax unless a change meaningfully improves safety or simplicity.
2. **Safety over compatibility.** Do not reproduce C behavior that creates avoidable hazards.
3. **Convenience by default, control when needed.** Programs do not need to manage memory to be written, but explicit resource management and allocation facilities exist.
4. **Embedding is first-class.** The runtime and the C API are designed together. The CLI is a thin host of the same runtime that applications embed.
5. **Small.** Keep the type system approachable. Features that are not needed for the above are deferred (section 11).

### 1.2 Goals and non-goals

**Goals**

- Make native application scripting straightforward for C developers, including integration without a separate runtime installation.
- Keep the runtime independent of the command-line executable.
- Provide a C API for creating and destroying VMs, loading and running source, registering native functions and types, calling script functions, exchanging values, and reporting errors (section 10).
- Keep adoption and performance claims evidence-based until a runnable interpreter and a small embedded host example exist.

**Non-goals**

- Replacing C, C++, or established general-purpose systems languages.
- Source compatibility with C, or retaining C's full programming model.
- A header-file system, a preprocessor, classes and inheritance, operator overloading, or a complex ownership or lifetime system.
- A complete security boundary for untrusted scripts based on checked operations alone.

### 1.3 Open design questions

- Are the proposed spellings that depart from C (`T name[..]` for dynamic arrays, `new`, `import`, `export`, the `a[i:j]` slice expression) the right ones, or should they be closer to C?
- Should the first release include `any` and sum types for host-value exchange, or are typed native handles enough (section 11)?
- How should arenas interact with the collector (4.4), and what should the host-facing rooting API look like (10.3)?
- Which audience and host application demonstrate a compelling reason to choose EasyC over Lua, Wren, Janet, or another embedding option? This is unvalidated until the embedding example in section 10.5 exists.

The syntax and semantics below are proposals that make these questions concrete. Examples illustrate a direction; they do not by themselves settle the final language.

## 2. Lexical Structure

- Source is UTF-8. Comments are `// line` and `/* block */` (block comments do not nest). Semicolons are required where C requires them.
- Identifiers match `[A-Za-z_][A-Za-z0-9_]*`.
- Integer literals: `42`, `0x2A`, `0b101`, `1_000`. Float literals: `3.14`, `1e-3`. Char literals: `'a'` (a Unicode code point). String literals: `"text"` with escapes `\n \t \\ \" \0 \xNN \u{...}`.
- Literals `true`, `false`, and `NULL`.
- **Reserved words:** `typedef struct enum const if else for while do switch case default break continue fallthrough return goto try catch throw defer new import export NULL true false bool string void`, plus all built-in type names.
- There is no preprocessor. `#` is not a valid token.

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
| `string` | Immutable UTF-8 text (3.7) |
| `void` | No value; only valid as a return type |

### 3.2 Declarators

Declarations use C's `type name` form. Declarator syntax is a **restricted subset of C's**:

```c
int x = 1;
int *p = &x;                   // pointer to int
const int *q = &x;             // pointer to read-only int
int a[5];                      // fixed-size array
int s[] = a;                   // slice (a checked view)
int list[..];                  // dynamic array (growable)
typedef int (*BinaryOp)(int, int);   // function pointer type
BinaryOp op = add;
```

Rules:

- A declarator may contain `*` (pointer), one array suffix (`[N]`, `[]`, or `[..]`), or a function-pointer form `T (*name)(Params)`. Arrays of pointers (`int *a[4]`) are allowed. Pointers to arrays and arrays of arrays are not: use a struct.
- Function pointer types are declared through `typedef` (5.3), which is the only place the `(*name)(...)` form is needed.
- `const` follows C: `const int *p` is a pointer to a read-only `int`, and `int *const p` is a pointer that cannot be reseated.
- Type names are resolved before parsing declarations, so `a * b;` is an expression statement unless `a` names a type.

### 3.3 Zero values and initialization

Every variable is initialized. A declaration without an initializer gets the type's **zero value**: `0`, `0.0`, `false`, `'\0'`, `NULL`, `""`, zeroed arrays and structs, an empty dynamic array, and the enum member whose value is `0` (or the first member if none is `0`). Reading an uninitialized variable is therefore impossible. There are no implicit global variables.

### 3.4 Conversions

**Implicit conversions** are limited to those that cannot lose information:

- Widening within the same signedness (`int8` to `int32`), unsigned to a wider signed type, any integer of 32 bits or fewer to `double`, and `float` to `double`.
- `T *` to `const T *`.
- A fixed or dynamic array to a slice of the same element type (3.6).
- An integer literal to any integer type that can represent it; otherwise it is a load-time error.

Everything else needs an explicit C-style cast `(type)expr` (6.1). There are no implicit narrowing conversions:

```c
int x = 10;
float y = x;     // OK: widening
int z = 3.14;    // load-time error
int w = (int)3.14;   // OK: 3 (explicit, truncates toward zero)
```

Mixed signed/unsigned arithmetic is a load-time error without a cast. Conditions in `if`, `while`, `for`, `?:`, `&&`, `||`, and `!` must be `bool`: there is no integer or pointer truthiness. Write `if (p != NULL)`.

### 3.5 Pointers

- `T *` is a **managed pointer**. It may be `NULL`. It keeps its target alive and may point to a variable, a struct member, an array element, or a heap object. `&x` takes the address of an lvalue, `*p` dereferences, and `p->m` accesses a member. `.` does not auto-dereference: use `->` on pointers and `.` on values, as in C.
- Dereferencing `NULL` throws an `error`. It never has undefined behavior.
- Taking the address of a local promotes it to the heap, so pointers to locals are always safe to return.
- **There is no pointer arithmetic**: no `p + n`, `p++`, or `p[i]`, no pointer subtraction, and no ordering comparisons. `==` and `!=` compare identity. Traverse data with arrays, slices, and `for` loops (3.6).
- There are no `void *`, no pointer-to-integer casts, and no pointer reinterpretation.
- **Raw native pointers do not exist in the language.** Native memory is reached through host-registered functions or opaque handle types (4.5, 10.2).

### 3.6 Arrays, slices, and dynamic arrays

- `T name[N]` is a fixed-size **value** type: `N` is a constant expression and the array is copied on assignment and when passed or returned. Arrays do not decay to pointers.
- `T name[]` is a **slice**: a bounds-checked view over an array or heap buffer. It has `.len` and is indexed with `s[i]`. Indexing out of range throws an `error`. A fixed or dynamic array converts implicitly to a slice, so functions that read or write elements take slices:

```c
int sum(const int values[]) {
    int total = 0;
    for (int v : values) { total += v; }
    return total;
}

int a[4] = {1, 2, 3, 4};
int t = sum(a);        // 10
```

- `T name[..]` is a **dynamic array**: a growable, managed array and a reference type. It has `.len` and is manipulated through the built-in functions `array_push(xs, v)`, `array_pop(xs)`, `array_insert(xs, i, v)`, `array_remove(xs, i)`, and `array_clear(xs)`. It is indexed like a slice with the same bounds checks.
- `a[i:j]` yields a slice over elements `i` up to `j` of an array, slice, dynamic array, or string. A slice of a dynamic array is valid until the array next grows.
- `new T[n]` allocates a zeroed, garbage-collected buffer of `n` elements and returns a slice (4.2).
- Initializers use C-style braces and designators: `int a[3] = {1, 2, 3};`, `int xs[..] = {1, 2, 3};`.
- Bounds checking is always on.

### 3.7 Strings

- `string` is an immutable, length-carrying UTF-8 byte sequence, not null-terminated. `==` compares contents and `+` concatenates.
- `s.len` is the length in bytes. `s[i]` yields a `byte`. `s[a:b]` yields a `string`. `for (char c : s)` iterates over code points.
- The zero value is `""`. Mutable text is built with the built-in `StringBuilder` type.
- `print` accepts a printf-style format and arguments that are type-checked at load time when the format is a literal: `print("Hello, %s!", name);`. String interpolation (`"Hello, {name}!"`) is deferred until the core language works.

### 3.8 Structs and enums

```c
struct Player {
    string name;
    int health;
    int max_health;
};

enum Color { RED, GREEN = 5, BLUE };

Player player = { .name = "Alice", .health = 100, .max_health = 100 };
```

- Struct and enum names are type names; the `struct` and `enum` keywords are not needed at the point of use. Declarations end with `;` as in C.
- **Structs are value types**: assignment, argument passing, and return copy them. Share with `Player *`. Omitted members in an initializer get zero values.
- Structs whose members are all plain data (numbers, `bool`, `char`, arrays of those, and nested plain structs) have **C-compatible layout** (declaration order, natural alignment), so hosts can share them by layout.
- **Enum members** are global constants, as in C, and two enums declaring the same member name is a load-time error. Enums convert to and from integers only through a cast, and a value with no matching member throws. `switch` over an enum with no `default` must cover every member.
- `==` is defined for plain-data structs (member-wise), enums, pointers (identity), and strings (by content).
- Unions are deferred (section 11).

## 4. Memory Management

EasyC uses a **mixed model** with three categories. Ordinary programs only ever use the first.

### 4.1 Garbage-collected memory (the default)

Structs, strings, slices' buffers, dynamic arrays, and anything created with `new` are garbage-collected. Nothing needs to be released. A promoted local (3.5) is also garbage-collected. **GC-managed objects can never be manually freed.** There is no `free`, which removes the double-free and dangling-pointer cases of C.

### 4.2 `new`

```c
Player *player = new Player;                       // zeroed
Player *boss = new Player{ .name = "Boss", .health = 500 };
int buf[] = new int[1024];                         // zeroed slice
```

`new T` allocates a zeroed `T` and returns `T *`. `new T{ ... }` initializes it. `new T[n]` returns a slice. A negative or too-large size throws an `error`, and the host's memory limit applies.

### 4.3 Explicitly managed resources and `defer`

Files, sockets, operating-system handles, and other external resources have explicit lifecycles. They are host-registered **resource types** (10.2) created and closed through functions:

```c
void read_save_file() {
    File *file = file_open("save.dat", FILE_READ);
    if (file == NULL) { return; }
    defer file_close(file);

    // Read file contents.
}
```

- `defer stmt;` schedules `stmt` to run when the enclosing **block** exits, in last-in-first-out order, whether by `break`, `continue`, `return`, or an error.
- Using a resource after it is closed throws an `error`. A host may also register a finalizer so an unclosed resource is cleaned up when collected, but scripts should not rely on this.

### 4.4 Arenas (optional manual allocation)

For temporary data and performance-sensitive code, scripts can allocate from an **arena** and release everything at once:

```c
Arena *arena = arena_create(1024);
defer arena_destroy(arena);

Player *p = new(arena) Player;
int scratch[] = new(arena) int[256];
```

- `new(arena) T` and `new(arena) T[n]` allocate from the arena instead of the collector. Arena allocations are zeroed and count against the memory limit.
- `arena_reset(arena)` and `arena_destroy(arena)` invalidate every allocation made from it. Pointers and slices into an invalidated arena stay valid values (they can be compared, copied, and stored), but reading or writing through them throws an `error`.
- Hosts can create arenas per script execution and reclaim all temporary allocations afterward.
- How the collector treats pointers stored in arena memory is an open question (1.3).

### 4.5 Native memory

Scripts cannot hold raw native pointers. A host application shares memory with scripts by registering plain-data structs (shared by layout), opaque handle types, and native functions that operate on them. Any raw or unchecked operation belongs behind that deliberately restricted host interface.

## 5. Declarations

The top level of a file contains **declarations only**: variables, functions, `struct`, `enum`, `typedef`, and `import`. There are no header files and no forward declarations: top-level names are visible throughout their file regardless of order. Code runs from `main`.

### 5.1 Variables

```c
int y = 5;
int z;                // zero value
const int MAX = 100;  // constant (usable in array sizes)
auto x = 5;           // inferred type (int)
```

`auto` infers a local or global's type from its initializer. Global initializers may be arbitrary expressions and run once per file, in textual order, when the file is first loaded.

### 5.2 Functions

```c
int add(int a, int b) { return a + b; }
void greet(string name) { print("hi %s", name); }
```

- Return types are always written. Parameters are `type name` separated by commas.
- Function names are not overloaded. There are no default parameter values.
- A function name used as a value is a function pointer (5.3).
- Proper tail calls are not guaranteed.

### 5.3 Type aliases and function pointers

`typedef Type Name;` gives a new name to a type, and is how function pointer types are written:

```c
typedef int (*BinaryOp)(int, int);
typedef Node *NodeRef;

int apply(BinaryOp op, int a, int b) { return op(a, b); }
int r = apply(add, 2, 3);
```

- Aliases are transparent: an alias and its underlying type are the same type.
- A function pointer may be `NULL`; calling it throws an `error`. Function pointers compare by identity.
- Function pointers do not capture variables. Closures are deferred (section 11).

## 6. Expressions

Operators and precedence follow C, with these differences:

- No comma operator. Assignment may be used as an expression but not directly as a condition.
- Pointer arithmetic does not exist (3.5).
- Added: `a[i:j]` slicing (3.6).
- Integer overflow, division by zero, out-of-range shifts, and failed conversions throw an `error`. Wrapping arithmetic is available as `wrapping_add`, `wrapping_sub`, and `wrapping_mul`.
- Floating-point follows IEEE-754 (no exception on NaN or infinity).
- Evaluation order is left to right for operands and arguments.

### 6.1 Casts

`(type)expr` is the only explicit conversion and replaces C's unchecked casts.

- **Numeric:** narrowing that does not fit throws. `float` or `double` to an integer truncates toward zero and throws on NaN or out-of-range values.
- **Enum and integer:** allowed in both directions; a value with no matching member throws.
- **Pointer casts:** none, apart from the implicit `T *` to `const T *`.
- **Unrelated types:** a load-time error.
- To text: `to_string(value)` formats numbers, `bool`, and `char`. Parsing is `bool parse_int(string s, int *out)` and `bool parse_double(string s, double *out)`, which return whether parsing succeeded.

### 6.2 Built-in functions

These are ordinary functions known to the type checker, not macros: `print`, `to_string`, `parse_int`, `parse_double`, `assert(cond, msg)`, `array_push`, `array_pop`, `array_insert`, `array_remove`, `array_clear`, `arena_create`, `arena_reset`, `arena_destroy`, `copy(dst, src)` (copies `src.len` elements into a slice at least as long, with `memmove` semantics), and `sizeof(T)` for plain-data types. The standard library will add math, string, and I/O functions (I/O only when the host allows it).

## 7. Statements

C's `if`, `else`, `while`, `do/while`, `for`, `return`, `break`, `continue`, and blocks are unchanged, with these additions:

- **`for` bindings are per-iteration.**
- **`for (T x : expr)`** iterates over arrays, slices, dynamic arrays, and strings (as `char`).
- **Labels:** `outer: for (...) { ... break outer; }`. `continue label;` also works.
- `defer` runs at block exit (4.3).

### 7.1 `switch`

```c
switch (color) {
    case RED:
    case GREEN:         // stacked labels share a body
        handle();
        break;
    case BLUE:
        fallthrough;
    default:
        other();
        break;
}
```

- Every non-empty case body must end in `break`, `fallthrough`, `return`, `continue`, `throw`, or `goto`; otherwise it is a load-time error.
- `break` inside a `switch` exits the switch only; use a labeled break to exit an enclosing loop.
- Cases may switch on integers, `char`, enums, and strings.

### 7.2 `goto`

`goto label;` may only jump within the same function. It may not jump into a block, past a variable initialization into its scope, or into a `try`. Jumping out of `try` blocks and `defer` scopes is allowed and runs the intervening cleanup.

## 8. Errors

Runtime failures (bounds violations, `NULL` dereference, overflow, failed casts, use after close) throw an `error`. Scripts may also throw their own:

```c
try {
    int n = (int)risky();
} catch (error e) {
    print("%s", e.message);
}

throw error{ .message = "bad input", .code = 12 };
```

- The built-in `struct error { string message; int code; string trace; }`.
- Cleanup belongs in `defer`; there is no `finally`.
- An uncaught `error` in `main` stops the program, reports the message and trace to the host's error sink, and makes the CLI exit with status 70.
- Exceeding a host-imposed instruction or memory limit is **not catchable** by scripts; it is reported to the host (10.4).

## 9. Modules

There are no namespaces. Each file is a module, and a file's top level is one flat scope.

- Declarations are **private unless marked `export`**: `export int f() {}`, `export struct S {};`, `export typedef int (*Op)(int);`, `export const int X = 1;`.
- `import "path";` imports all exports of a file into the current file's top-level scope. It may only appear at top level. Imports are not re-exported: a file sees the exports of the files it imports, not of the files they import, and `export import` is an error.
- A name declared in the importing file hides an imported name. If two imported files export the same name, using that name is a load-time error that names both files; declaring the name locally resolves it. Use a name prefix (`geo_dist`) to keep related names apart, as C libraries do.
- Paths must be string literals. They resolve relative to the importing file, then through host-configured search paths, with a default `.ec` extension (added when the last path component has no extension). A candidate path is normalized lexically (`.` and `dir/..` components are removed, `\` becomes `/`); the result is the file's canonical identifier. The host may replace the loader entirely (for virtual file systems or sandboxing).
- **Each file loads once**, keyed by its canonical identifier. Every import of it shares the same exports and global state. Its global initializers run at first load, after the initializers of the files it imports.
- **Circular imports** are allowed. Declarations are collected before any initializer runs. In a cycle, the file reached first through the imports is initialized last. If an initializer reads or writes a global of a file in the cycle that has not been initialized yet, directly or through a function of that file, it throws an `error`. Calling such a function is allowed as long as it does not use its file's globals.
- The entry function is `int main()` or `int main(string args[])`, invoked only for the entry file. Imported files' `main` functions are never run, and the host may call any exported function.
- Host-provided constants (`ec_define_const`, 10.2) appear as global `const` values in every file.

## 10. Embedding (proposed)

The runtime is usable independently of the CLI, and the CLI uses the same runtime through the same stable C API. The API is designed with the language, not after it.

### 10.1 Workflow

```c
#include <easyc.h>

int main(void) {
    ec_State *S = ec_new(NULL);
    ec_register_native(S, "void print_message(string msg)", native_print_message, NULL);

    ec_Module *m;
    if (ec_load_file(S, "script.ec", &m) != EC_OK || ec_run_main(S, m, NULL) != EC_OK) {
        const ec_Diagnostic *d = ec_diagnostics(S, NULL);
        fprintf(stderr, "%s\n", d->message);
    }
    ec_free(S);
    return 0;
}
```

The exact API will change; the workflow should stay this simple.

### 10.2 Host capabilities

| Capability | Priority |
| --- | --- |
| Create and destroy independent VM instances | Essential |
| Load and run source strings and files | Essential |
| Register native functions, using a C-style prototype checked against the script's types | Essential |
| Call exported script functions from C, and exchange values | Essential |
| Runtime error and diagnostic reporting | Essential |
| Register plain-data structs (shared by layout) and opaque handle or resource types | Important |
| Host-provided constants | Useful |
| Custom allocators | Important |
| Memory and instruction limits | Important |

### 10.3 Garbage collection and native references

The collector is **non-moving mark-and-sweep** initially, so addresses of managed objects do not change while native code holds them. Even so, the collector must know about script values held by native code. A documented rooting mechanism is required: values on the API's value stack are roots, and values a host keeps longer must be held in an explicit reference handle that the host releases. Native code must not retain a managed pointer outside these mechanisms.

### 10.4 Limits and sandboxing

Hosts can set memory and instruction limits and an interrupt flag. Bounds checking, checked arithmetic, and a restricted API are not a complete security sandbox. If untrusted scripts become a target, host capabilities, execution limits, and isolation need deliberate, separate design.

### 10.5 Validation target

The first validation target is a small C or C++ host application that registers a native function, runs a script, calls a script function, and reports an error. A graphical or game demonstration with its logic scripted in EasyC would communicate the purpose best. Until one exists, the embedding workflow and its advantages over Lua, Wren, and Janet remain unvalidated.

## 11. Deferred features

These were in earlier drafts or are common in other languages. They are excluded from the first implementation until a demonstrated need exists. Earlier-draft syntax is shown for reference only.

| Feature | Status |
| --- | --- |
| Macros (`define`, `name!(...)`) and `if const` | Deferred; no preprocessor |
| Generics | Not initially |
| Sum types, tuples, intersection types, `any` | Deferred; typed native handles cover host exchange for now |
| Nullable-type syntax `T?`, `??`, `?.` | Dropped; pointers may be `NULL` and are checked |
| Methods and `Type.method` syntax | Dropped; use functions with a name prefix (`Player_damage(&p, 5)`) |
| Closures and anonymous functions | Deferred; function pointers only |
| Built-in map type | Deferred; may return as a standard-library or host-registered type |
| Unions | Deferred |
| Pointer arithmetic, `alloc!`, `free!`, `resize!` | Dropped in favor of slices, `new`, and arenas |
| Classes, inheritance, operator overloading, multiple inheritance | No |
| Async/await | Later, if needed |
| Complex ownership or lifetime system | No |
| String interpolation | After the core language works |
