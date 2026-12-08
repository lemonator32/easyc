# EasyC Language Specification

*Draft 0.3 · December 2, 2026*

## 1. Overview

EasyC is an early-stage language with a working interpreter, which implements this draft. EasyC is a small, statically typed, **C-inspired scripting language** for native applications, with traditional C-style syntax, automatic memory management by default, explicit control where it is needed, checked operations, and a first-class C embedding API. A source file is parsed, name-resolved, and type-checked at **load time**, then executed on a bytecode VM at **run time**.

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
- ~~Should the first release include `any` and sum types for host-value exchange?~~ Settled: `any` is not planned, maps were added (3.6.1), and sum types stay deferred as a possible checked, tagged union (section 11, [`DEFERRED_FEATURES.md`](DEFERRED_FEATURES.md)).
- Which audience and host application demonstrate a compelling reason to choose EasyC over Lua, Wren, Janet, or another embedding option? Example hosts and benchmarks exist (10.5), but this is still unvalidated.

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
| `Bytes` | Immutable binary data (3.7.1) |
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
int ages[string];              // map from string to int (3.6.1)
typedef int (*BinaryOp)(int, int);   // function pointer type
BinaryOp op = add;
```

Rules:

- A declarator may contain `*` (pointer), one array suffix (`[N]`, `[]`, `[..]`, or a map's `[K]`, where `K` names a type), or a function-pointer form `T (*name)(Params)`. Arrays of pointers (`int *a[4]`) are allowed. Pointers to arrays and maps, arrays of arrays, and maps of arrays or maps are not: use a struct.
- The `(*name)(...)` form is allowed in a `typedef`, a struct member and a function parameter (5.3). Elsewhere, function pointer types are named with `typedef`.
- `const` follows C: `const int *p` is a pointer to a read-only `int`, and `int *const p` is a pointer that cannot be reseated.
- Type names are resolved before parsing declarations, so `a * b;` is an expression statement unless `a` names a type, and `int a[N]` (an array of constant size `N`) and `int m[K]` (a map keyed by type `K`) cannot be confused.

### 3.3 Zero values and initialization

Every variable is initialized. A declaration without an initializer gets the type's **zero value**: `0`, `0.0`, `false`, `'\0'`, `NULL`, `""`, zeroed arrays, an empty dynamic array or map, and the enum member whose value is `0` (or the first member if none is `0`). A struct gets its members' default values, and zero values for members without one (3.8.1). Reading an uninitialized variable is therefore impossible. There are no implicit global variables.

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

#### 3.6.1 Maps

`V name[K]` is a **map** from keys of type `K` to values of type `V`. Like a dynamic array it is a managed reference type: assignment and passing share the map, and the zero value is a new empty map. A function that returns a map uses a `typedef` (`typedef int Counts[string];`).

```c
int ages[string];
ages["bob"] = 42;              // insert, or replace the value
ages["bob"]++;                 // update in place
int a = ages["bob"];           // throws an error if the key is missing
if (map_has(ages, "ann")) { ... }
for (string name : ages) print("%s %d", name, ages[name]);
```

- **Keys** may be integers, `char`, `bool`, enums, `string` and `Bytes`: the types whose `==` compares values and never fails. Floating-point keys are not allowed (NaN is not equal to itself, and `0.0 == -0.0` while their bits differ), and neither are structs or pointers.
- **Reading a missing key throws an `error`**, as an index out of range does. `map_has(m, k)` tests for a key and `map_get(m, k, &v)` stores its value and returns whether it was present. `map_remove(m, k)` removes a key and returns whether it was present; `map_clear(m)` removes every key. `m.len` is the number of entries.
- **Iteration** (`for (K k : m)`) visits keys in insertion order, the same on every platform and every run. Replacing a value keeps its key's position; removing a key and inserting it again moves it to the end. Adding or removing keys while a loop iterates over the map throws an `error` at the loop's next step; replacing values is allowed.
- **No address of a map element can be taken**, because entries move when the map grows: `&m[k]`, `&m[k].field`, slicing an array inside an entry, and passing such an array as a slice are load-time errors. Reading, assigning and updating entries in place (`m[k].hp -= 1`) are allowed. To share an entry, store pointers in the map.
- Maps have no `==`, no brace initializer, and no `const` form yet.

### 3.7 Strings

- `string` is an immutable, length-carrying UTF-8 byte sequence, not null-terminated. `==` compares contents and `+` concatenates.
- `s.len` is the length in bytes. `s[i]` yields a `byte`. `s[a:b]` yields a `string`. `for (char c : s)` iterates over code points.
- The zero value is `""`. Mutable text is built with the built-in `StringBuilder` type.
- `print` accepts a printf-style format and arguments that are type-checked at load time when the format is a literal: `print("Hello, %s!", name);`. String interpolation (`"Hello, {name}!"`) is deferred until the core language works.

#### 3.7.1 Bytes

- `Bytes` is an immutable, length-carrying byte sequence that is not text. `b.len`, `b[i]` (a `byte`), `b[a:b]` (a `Bytes`), `for (byte x : b)`, `==` and `!=` work as for strings; `+`, ordering, `switch` and formatting do not. The zero value is empty. `Bytes` and `string` do not convert implicitly; `string_to_bytes`, `bytes_to_string` (which checks for valid UTF-8) and `bytes_to_hex` convert explicitly. Bytes are built with the built-in `BytesBuilder` type.
- `to_bytes(v)` returns the bytes of a plain-data value (3.8): its C layout with every number in little-endian order and every padding byte 0. A `bool` is one byte, a `char` a 4-byte code point, and an enum a 4-byte signed value. The encoding is the same on every platform.
- `from_bytes(data, &v)` decodes such bytes into a plain-data variable. Data whose length is not `sizeof` of its type throws an `error`. A `bool` byte other than 0 or 1, an enum value that is no member, or an invalid code point makes it return `false` and store nothing; otherwise it stores the value and returns `true`.
- There is no view of a value's memory as bytes: values are not stored in their C layout, and a view could create values the type system rules out.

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
- **Structs are value types**: assignment, argument passing, and return copy them. Share with `Player *`. Omitted members in an initializer get their default values (3.8.1).
- Structs whose members are all plain data (numbers, `bool`, `char`, arrays of those, and nested plain structs) have **C-compatible layout** (declaration order, natural alignment), so hosts can share them by layout.
- **Enum members** are global constants, as in C, and two enums declaring the same member name is a load-time error. Enums convert to and from integers only through a cast, and a value with no matching member throws. `switch` over an enum with no `default` must cover every member.
- `==` is defined for plain-data structs (member-wise), enums, pointers (identity), and strings (by content).
- Unions are deferred (section 11).

#### 3.8.1 Default values and members with a body

A struct member may have a **default value**, written `= value` after it. A member may also be written as a function with a body: it is a function pointer member whose default value is that function. This lets methods be written inside the struct:

```c
struct Foobar {
    int a = 0;
    int add(const Foobar *self, int b) {
        return self->a + b;
    }
    int (*sub)(const Foobar *self, int b);   // no default: NULL
};

Foobar foobar;            // { .a = 0, .add = Foobar.add, .sub = NULL }
foobar.:add(2);           // 2
Foobar.add(&foobar, 2);   // the default itself, called directly
```

- **Every new value starts from the defaults**: variables without an initializer, members omitted from a brace initializer, `new T`, `new T[n]`, arena allocations, elements of fixed arrays, and structs held by value in other structs. A member without a default gets its zero value (3.3).
- **`Type.member`** is a member's default value. It is an ordinary expression: `Foobar.add` is a function pointer that can be called, stored, or used to restore a member (`foobar.add = Foobar.add;`). Naming a member without a default is a load-time error.
- **Defaults are immutable.** Assigning to `Type.member` is a load-time error. Instances get their own copy, so changing a member of one instance never changes the default or another instance.
- **The two function forms differ.** `R (*name)(params)` declares a function pointer member, either without a default or with `= function`. `R name(params) { ... }` declares a member whose default is the body; it must have a body (`R name(params);` is an error). The body is a function named `Struct.name`. It is not in scope by its plain name, and is reached only as `Struct.name`. The member is still a function pointer: it can be reassigned per instance, and `.:` works with it as with any function-pointer member (6.3).
- **Defaults may be any expression.** A default that is not a constant is computed **once**, in its file's top-level code (5.0), at the struct's position. Like a global initializer, it may only use the file's globals declared before the struct. Creating a value of the struct before its defaults are computed (for example, in top-level code above the struct) throws an `error`. A scalar constant default is itself a constant: `int table[Point.x];` is allowed.
- A default may not refer to itself, even through another default of the same struct.
- Members that hold dynamic arrays or maps cannot have defaults, because every instance would share the one array or map.
- Host structs (10.2) cannot have defaults. A host that creates a struct by its C layout does not get defaults.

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
- `Arena` is a built-in handle type: it can only be used through a pointer, and an `Arena *` cannot cross the C API. `arena_create(chunk_bytes)` takes the size of the blocks the arena allocates from (0 picks a default). Using a `NULL` or destroyed arena (allocating from it, resetting it, or destroying it again) throws an `error`.
- The collector traces arena memory, so it may hold strings, dynamic arrays, and pointers to collected objects, and collected objects may hold pointers into an arena. An arena that is never destroyed is collected like any other object once nothing refers to it or to its memory.
- `new(arena)` cannot create dynamic arrays, and strings are never allocated in an arena.

### 4.5 Native memory

Scripts cannot hold raw native pointers. A host application shares memory with scripts by registering plain-data structs (shared by layout), opaque handle types, and native functions that operate on them. Any raw or unchecked operation belongs behind that deliberately restricted host interface.

## 5. Declarations

The top level of a file contains declarations (variables, functions, `struct`, `enum`, `typedef`, and `import`) and **top-level statements**. There are no header files and no forward declarations: top-level names are visible throughout their file regardless of order.

### 5.0 Top-level code

A file's global initializers and top-level statements form its **top-level code**. It runs once per file, in textual order, when the file is initialized (9). This makes a file usable as a script, like Lua, Python, or JavaScript:

```c
struct Pair { int x; int y; };

Pair pair = { .x = 0, .y = 0 };
print("(%d, %d)", pair.x, pair.y);
pair.x = 3;
```

- Every variable declared directly at the top level is a **global**, visible to every function of the file. Variables declared inside a top-level block, loop, or `catch` are local to that statement.
- Top-level code may not use a global of its own file that is declared further down, because it has not been initialized yet. This is a load-time error, except for compile-time constants. A **function** called from top-level code may still read such a global and sees its zero value.
- `return`, `goto`, and `defer` are not allowed directly in top-level code. `defer` is allowed inside a top-level `{ }` block, where it runs at the end of the block. Statements cannot be `export`ed.
- An uncaught `error` in top-level code stops the program like one in `main` (8).
- The entry file's `main`, if it has one, runs **after** the top-level code of the entry file and of every file it imports (9). A file without `main` is a script: running it runs its top-level code, and its exit status is 0.

### 5.1 Variables

```c
int y = 5;
int z;                // zero value
const int MAX = 100;  // constant (usable in array sizes)
auto x = 5;           // inferred type (int)
```

`auto` infers a local or global's type from its initializer. Global initializers may be arbitrary expressions. They are part of the file's top-level code (5.0), so they run once per file, in textual order with its top-level statements, when the file is initialized.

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

Struct members and function parameters may also be written with the function pointer form directly, without a `typedef`:

```c
struct Counter {
    int n;
    int (*get)(const Counter *self);
    void (*reset)(Counter *self), (*bump)(Counter *self);
};

int fold(const int xs[], int start, int (*op)(int acc, int x));
```

The inline form is limited to struct members and parameters; variables, return types and arrays of function pointers use a `typedef`. A member or parameter written inline has the same type as the equivalent `typedef`.

- Aliases are transparent: an alias and its underlying type are the same type.
- A function pointer may be `NULL`; calling it throws an `error`. Function pointers compare by identity.
- Function pointers do not capture variables. Closures are deferred (section 11).

## 6. Expressions

Operators and precedence follow C, with these differences:

- No comma operator. Assignment may be used as an expression but not directly as a condition.
- Pointer arithmetic does not exist (3.5).
- Added: `a[i:j]` slicing (3.6).
- Added: `x.:m(args)` and `p->:m(args)` method calls (6.3), and C23-style `[[...]]` attributes with `[[delegate]]` (6.4).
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

These are ordinary functions known to the type checker, not macros: `print`, `to_string`, `parse_int`, `parse_double`, `assert(cond, msg)`, `array_push`, `array_pop`, `array_insert`, `array_remove`, `array_clear`, `map_has`, `map_get`, `map_remove`, `map_clear`, `arena_create`, `arena_reset`, `arena_destroy`, `to_bytes`, `from_bytes`, `copy(dst, src)` (copies `src.len` elements into a slice at least as long, with `memmove` semantics), and `sizeof(T)` for plain-data types. The standard library will add math, string, and I/O functions (I/O only when the host allows it).

### 6.3 Method calls

`.:` and `->:` call a function-pointer member and pass the object as the first argument, like Lua's `obj:method()`:

```c
typedef int (*GetFn)(const Counter *self, int add);

struct Counter {
    int n;
    GetFn get;
};

Counter c = {.n = 1, .get = counter_get};
Counter *p = &c;
c.:get(2);    // same as c.get(&c, 2)
p->:get(2);   // same as p->get(p, 2)
```

- The member must be a function pointer whose first parameter is a pointer (optionally to `const`) to the receiver's struct type. Any other member is a compile error.
- `.:` needs a struct value that can have its address taken (a variable, member or element), as `&x` does. `->:` needs a pointer to a struct.
- The receiver is evaluated once: `next()->:m()` calls `next` a single time.
- `.:` and `->:` must be followed by an argument list. They do not form a value on their own.

### 6.4 Attributes and `[[delegate]]`

Attributes use the C23 syntax `[[name]]`, and several can be written as `[[a, b]]` or `[[a]] [[b]]`. An empty `[[]]` is allowed anywhere a declaration or statement may start. An unknown attribute is a compile error. The only attribute so far is `[[delegate]]`.

`[[delegate]]` marks a struct member that `.:` and `->:` search when the struct itself lacks the method. It lets many objects share one vtable:

```c
typedef void (*SpeakFn)(Animal *self);
typedef void (*MoveFn)(Animal *self, int amount);

struct AnimalVtable {
    SpeakFn speak;
    MoveFn move;
};

struct Animal {
    [[delegate]] AnimalVtable *vptr;
    int age;
};

AnimalVtable vtable = {.speak = Animal_speak, .move = Animal_move};
Animal animal = {.vptr = &vtable, .age = 5};
animal.:speak();    // same as animal.vptr->speak(&animal)
animal.:move(3);    // same as animal.vptr->move(&animal, 3)
```

- The member must be a pointer to a struct. A struct has at most one `[[delegate]]` member, and attributes apply only to struct members.
- Lookup checks the struct's own members first, then its delegate's, then the delegate's delegate, and so on. The first member found with that name is called, and the self argument is always the original receiver. A chain that loops back on itself stops the search.
- The method's first parameter must still be a pointer to the receiver's struct (`Animal *` above), not the vtable's.
- Delegation applies only to `.:` and `->:`. Plain `animal.speak` is still an error, because `Animal` has no member `speak`.
- A `NULL` delegate pointer throws an `error` when the call loads the method through it.

## 7. Statements

C's `if`, `else`, `while`, `do/while`, `for`, `return`, `break`, `continue`, and blocks are unchanged, with these additions:

- **`for` bindings are per-iteration.**
- **`for (T x : expr)`** iterates over arrays, slices, dynamic arrays, strings (as `char`), `Bytes` (as `byte`), and the keys of maps, in insertion order (3.6.1).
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
- An uncaught `error` in `main` or in top-level code stops the program, reports the message and trace to the host's error sink, and makes the CLI exit with status 70.
- Exceeding a host-imposed instruction or memory limit is **not catchable** by scripts; it is reported to the host (10.4).

## 9. Modules

There are no namespaces. Each file is a module, and a file's top level is one flat scope.

- Declarations are **private unless marked `export`**: `export int f() {}`, `export struct S {};`, `export typedef int (*Op)(int);`, `export const int X = 1;`.
- `import "path";` imports all exports of a file into the current file's top-level scope. It may only appear at top level. Imports are not re-exported: a file sees the exports of the files it imports, not of the files they import, and `export import` is an error.
- A name declared in the importing file hides an imported name. If two imported files export the same name, using that name is a load-time error that names both files; declaring the name locally resolves it. Use a name prefix (`geo_dist`) to keep related names apart, as C libraries do.
- Paths must be string literals. They resolve relative to the importing file, then through host-configured search paths, with a default `.ec` extension (added when the last path component has no extension). A candidate path is normalized lexically (`.` and `dir/..` components are removed, `\` becomes `/`); the result is the file's canonical identifier. The host may replace the loader entirely (for virtual file systems or sandboxing).
- **Each file loads once**, keyed by its canonical identifier. Every import of it shares the same exports and global state. Its top-level code (5.0) runs once, when the file is initialized, after the top-level code of the files it imports. Loading a file does not run it: it is initialized when the host starts it (`ec_run_main`, `ec_init_module`) or first calls into it or a file that imports it (10).
- **Circular imports** are allowed. Declarations are collected before any initializer runs. In a cycle, the file reached first through the imports is initialized last. If an initializer reads or writes a global of a file in the cycle that has not been initialized yet, directly or through a function of that file, it throws an `error`. Calling such a function is allowed as long as it does not use its file's globals.
- The entry function is `int main()` or `int main(string args[])`, invoked only for the entry file, after the top-level code has run. Imported files' `main` functions are never run (their top-level code is), and the host may call any exported function. `main` is optional: an entry file without it runs only its top-level code.
- Host-provided constants (`ec_declare`, 10.2) appear as global `const` values in every file.

## 10. Embedding

The runtime is a library with one public header, `include/easyc.h`, and the `easyc` CLI is a client of that same header. This section states what the embedding API guarantees. The comments in `include/easyc.h` specify each function exactly, and [`docs/EMBEDDING.md`](EMBEDDING.md) explains how to use them.

### 10.1 States and workflow

All work happens in an `ec_State`. States are independent: they share no globals, heap, host declarations, or registered functions. A state is not thread-safe, so each one is used by one thread at a time. An `ec_Config` sets the allocator, the memory and instruction limits, where `print` output and error traces go, and how source files are read. The core library never touches the file system itself: `ec_load_file` and `import` read files only through the host's `read_file` callback.

```c
#include <easyc.h>
#include <stdio.h>
#include <string.h>

static ec_Status log_message(ec_State *S, void *ud) {
    (void)ud;
    fprintf(stderr, "script: %s\n", ec_to_string(S, 0, NULL));
    return EC_OK;
}

int main(void) {
    static const char src[] = "int main() { log_message(\"hello\"); return 0; }";
    ec_State *S = ec_new(NULL);
    ec_Module *m;
    int exit_code = 0;
    ec_register_native(S, "void log_message(string msg)", log_message, NULL);
    if (ec_load(S, "script.ec", src, strlen(src), &m) != EC_OK ||
        ec_run_main(S, m, &exit_code) != EC_OK) {
        size_t n = 0;
        const ec_Diagnostic *d = ec_diagnostics(S, &n);
        if (n > 0) fprintf(stderr, "%s\n", d[0].message);
        exit_code = 1;
    }
    ec_free(S);
    return exit_code;
}
```

Every API function returns an `ec_Status` (or a value that signals failure, such as `NULL`). The library never terminates the process, never uses `setjmp`/`longjmp`, and does not stop on a misused call: it reports one as `EC_ERR_ARG` with a diagnostic.

### 10.2 Host capabilities

A host extends the language for its scripts with three kinds of declarations, made before it loads the scripts that use them:

- **`ec_declare`** adds constants, enums, and `typedef`s, written in EasyC syntax. They appear as global declarations in every file.
- **`ec_register_type`** adds a plain-data struct, which is shared with C by layout and copied in and out, or an opaque **handle** or **resource** type (`File *`). Scripts cannot create, dereference, or alter a handle; they can only pass back handles the host gave them. A resource is closed explicitly. Using one after it is closed throws an `error`, and an optional finalizer runs if an open resource is collected or the state is freed.
- **`ec_register_native`** adds a native function, given as an EasyC prototype such as `"int clamp_hp(int hp)"`. Scripts call it like any function, and the type checker checks those calls against the prototype.

Each declaration is checked when it is made. Scripts cannot redefine host declarations, and host declarations cannot change while a run is in progress or suspended.

Values cross between C and EasyC on a **value stack**. The types that can cross are `bool`, integers, `char`, floating-point numbers, `string`, `Bytes` (as its own value type, never as text), host structs (by value or pointer), handles, and function pointers whose own parameter and result types can cross. A host calls only the functions a script marks with `export`: by name with `ec_call`, or through a function handle that it looks up once with `ec_find_function` and calls with `ec_call_function`. A script passes a callback to the host as a function-pointer value, which the host calls with `ec_call_value`. Arguments are checked against the function's parameter types before it runs, and natives may call back into scripts.

### 10.3 Garbage collection and native references

The collector is **non-moving mark-and-sweep**. Values on the value stack are roots. To keep a script value longer, a host takes a reference (`ec_ref_new`) and releases it when done (`ec_ref_release`). `ec_free` releases any references that remain. Native code must not keep any other pointer to a script value, such as a string's text, after the value leaves the stack. Function handles need no reference, because script functions live as long as their state. Hosts can set `gc_stress` in the configuration to collect at every allocation, which exposes native code that breaks this rule.

### 10.4 Errors, limits, and isolation

When a run ends with an uncaught `error`, `ec_last_error` describes it exactly as a script would see it in `catch`: its message, its code (`-1` for errors raised by the runtime), and its trace, plus where it was raised. The same error is written to the configured error sink. Load errors are reported as diagnostics with file, line, and column.

Hosts can set a memory limit, which covers everything the state allocates, and an instruction limit for each run. A map operation counts as one step, so map keys are hashed with a seeded hash that scripts cannot predict, keeping them from choosing keys that collide; hosts running untrusted scripts should set `ec_Config.hash_seed` from a random source. `ec_interrupt` stops a run from another thread or a signal handler. Exceeding a limit is **not catchable** by scripts (section 8). In yield mode, a run that uses up its instruction budget is suspended rather than stopped, and `ec_resume` continues it with a fresh budget.

A script has no ambient authority: the language and its standard library have no file, network, process, clock, or environment access, so a script affects the world only through the natives its host registers. Checked operations, unforgeable handles, limits, and independent states contain a script, but they are not a complete security sandbox. Native functions run with the host's privileges and are the trust boundary. Memory and time spent inside natives are not counted against the limits. Hostile code needs operating-system isolation as well.

### 10.5 Validation

Three example host applications exercise the API (`examples/`): a scripted robot, a scheduler that runs untrusted scripts side by side, and a warehouse with hot-reloaded rules and an in-app console. `bench/README.md` compares interpreter performance, the host code for the same task, and the cost of calls between C and scripts with Lua, Wren, and Janet. Whether EasyC gives a C developer a compelling reason to choose it over those languages is still unvalidated. A graphical or game demonstration with its logic scripted in EasyC would test that best.

## 11. Deferred features

These were in earlier drafts or are common in other languages. They are excluded from the first implementation until a demonstrated need exists. Earlier-draft syntax is shown for reference only.

| Feature | Status |
| --- | --- |
| Macros (`define`, `name!(...)`) and `if const` | Deferred; no preprocessor |
| Generics | Not initially |
| `any` | No: it would move type errors to run time, and every need found has a typed answer ([`DEFERRED_FEATURES.md`](DEFERRED_FEATURES.md)) |
| Sum types, tuples, intersection types | Deferred; use a struct with an enum tag. Sum types may return once, as a checked, tagged `union` |
| Nullable-type syntax `T?`, `??`, `?.` | Dropped; pointers may be `NULL` and are checked |
| Classes and implicit `this` | No. A struct member written with a body (3.8.1) is a function pointer with a default; it takes `self` explicitly and is called with `.:` (6.3) |
| Closures and anonymous functions | Deferred; function pointers only. A callback takes an id and looks its data up in a map, as C's `void *user_data` does |
| Unions | Deferred: the precise collector needs to know which slots hold references, so a union of references needs a runtime tag (see sum types) |
| Pointer arithmetic, `alloc!`, `free!`, `resize!` | Dropped in favor of slices, `new`, and arenas |
| Classes, inheritance, operator overloading, multiple inheritance | No |
| Async/await | Later, if needed |
| Complex ownership or lifetime system | No |
| String interpolation | After the core language works |
