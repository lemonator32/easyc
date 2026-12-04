# A tour of EasyC

This guide teaches EasyC by example. It is written for readers who know some
C, but explains the places where EasyC differs. The
[language specification](EasyC%20Language%20Specification.md) has the precise
rules, and the [standard library reference](STDLIB.md) lists the functions
every program can use. To put EasyC inside an application of your own, read
[`EMBEDDING.md`](EMBEDDING.md) after this guide.

Every complete program in this guide runs as shown. Snippets without a `main`
can be typed into the REPL.

1. [Running programs](#running-programs)
2. [Variables and types](#variables-and-types)
3. [Functions and control flow](#functions-and-control-flow)
4. [Structs, enums and pointers](#structs-enums-and-pointers)
5. [Arrays, slices and dynamic arrays](#arrays-slices-and-dynamic-arrays)
6. [Strings](#strings)
7. [Errors](#errors)
8. [Cleaning up with `defer`](#cleaning-up-with-defer)
9. [Function pointers](#function-pointers)
10. [Programs in several files](#programs-in-several-files)
11. [Where to go next](#where-to-go-next)

## Running programs

Save this as `hello.ec`:

```c
int main() {
    print("Hello, world!");
    return 0;
}
```

and run it with the `easyc` tool (after [building](../README.md#building),
it is in `build/<preset>/bin`):

```text
$ easyc hello.ec
Hello, world!
```

`print` takes a `printf`-style format and adds a newline. The value `main`
returns is the program's exit status.

Other ways to use the tool:

- `easyc check hello.ec` type-checks a program without running it.
- `easyc repl` starts an interactive session. Type declarations, statements
  or expressions; an expression shows its value and type.
- `easyc debug hello.ec` runs a program under the debugger.

Programs are checked completely before any of their code runs. A type error
anywhere stops the program from starting, and the message points at the
problem:

```text
$ easyc check bad.ec
bad.ec:2:13: error: cannot implicitly convert a floating-point constant to 'int' in the initialization of 'n' (use an explicit cast, which truncates)
 2 |     int n = 2.5;
   |             ^~~
```

## Variables and types

```c
int count = 3;
double ratio = 0.75;
bool done = false;
char letter = 'é';          // a Unicode code point
string name = "Ada";
long big = 5_000_000_000;   // '_' separates digits
auto total = count * 2;     // the type (int) comes from the initializer
const int LIMIT = 100;
```

The integer types are `int8`, `int16`, `int`, `long` (32 and 64 bits), their
unsigned versions (`uint8` or `byte`, `uint16`, `uint`, `ulong`), and
`float` and `double`. Sizes are the same on every platform.

**Every variable has a value.** A declaration without an initializer gets the
type's zero value (`0`, `false`, `""`, `NULL`, or a zeroed struct), so
reading an uninitialized variable is impossible.

**Conversions that could lose information need a cast.** An `int` widens to
a `long` or `double` by itself, but going the other way is written out, and
the cast is checked:

```c
long big = 5_000_000_000;
int small = (int)big;     // error: value 5000000000 does not fit in 'int'
int whole = (int)2.9;     // 2: truncates toward zero
```

**Arithmetic is checked too.** Integer overflow and division by zero are
errors rather than undefined behavior. When wrapping is what you want, as in
a hash function, use `wrapping_add`, `wrapping_sub` or `wrapping_mul`.

**Conditions must be `bool`.** Write `if (n != 0)` and `if (p != NULL)`;
`if (n)` is an error.

## Functions and control flow

Functions look like C functions. There are no prototypes or headers: a
function can be used before or after its definition in the file.

```c
int main() {
    print("%d", gcd(84, 36));
    return 0;
}

int gcd(int a, int b) {
    while (b != 0) {
        int t = a % b;
        a = b;
        b = t;
    }
    return a;
}
```

`if`, `while`, `do`/`while`, `for`, `break`, `continue` and `return` work as in
C. EasyC adds a loop over the elements of an array or string, and labels to
break out of nested loops:

```c
int main() {
    int primes[5] = {2, 3, 5, 7, 11};
    int sum = 0;
    for (int p : primes) {
        sum += p;
    }
    print("sum %d", sum);

search:
    for (int i = 1; i < 10; i++) {
        for (int j = 1; j < 10; j++) {
            if (i * j == 42) {
                print("%d x %d", i, j);
                break search;
            }
        }
    }
    return 0;
}
```

```text
sum 28
6 x 7
```

`switch` works on integers, characters, enums and strings. A case does not
fall into the next one by accident: each non-empty case must end with
`break`, `return` or another jump, or with `fallthrough;` when falling
through is intended.

```c
string describe(string command) {
    switch (command) {
        case "go":
        case "run":
            return "moving";
        case "stop":
            return "stopped";
        default:
            return "unknown";
    }
}
```

## Structs, enums and pointers

```c
enum Kind { WARRIOR, MAGE };

struct Player {
    string name;
    Kind kind;
    int health;
};

void damage(Player *p, int amount) {
    p->health = max(p->health - amount, 0);
}

int main() {
    Player hero = { .name = "Ada", .kind = MAGE, .health = 30 };
    Player copy = hero;          // structs are values: this copies
    damage(&hero, 50);
    print("%s %d, copy %d", hero.name, hero.health, copy.health);

    Player *boss = new Player{ .name = "Boss", .health = 500 };
    damage(boss, 100);
    print("%s %d", boss->name, boss->health);
    return 0;
}
```

```text
Ada 0, copy 30
Boss 400
```

A struct or enum name is a type name by itself: write `Player`, not
`struct Player`. Members left out of an initializer get their zero values.

Memory is **garbage collected**. `new` allocates an object and there is no
`free`; an object lives as long as something points to it. Taking the
address of a local variable is safe even after the function returns.

Pointers are **checked**: following a `NULL` pointer is an error, and there
is no pointer arithmetic. To walk through elements, use an array or a slice.

Enum members are global constants, as in C. Converting between an enum and
an integer needs a cast, and casting a number that matches no member is an
error. A `switch` over an enum without a `default` must handle every member.

## Arrays, slices and dynamic arrays

EasyC has three kinds of arrays:

- `int a[4]` is a **fixed-size array**. It is a value: assigning it or
  passing it copies the elements.
- `int s[]` is a **slice**, a view of elements stored somewhere else. Use
  slices for function parameters, so the function accepts any kind of array.
- `int d[..]` is a **dynamic array**, which grows and shrinks with
  `array_push`, `array_pop`, `array_insert`, `array_remove` and
  `array_clear`.

Each kind has a `.len`, and every index is checked against it.

```c
double average(const int values[]) {
    if (values.len == 0) return 0.0;
    int total = 0;
    for (int v : values) total += v;
    return (double)total / values.len;
}

int main() {
    int fixed[4] = {1, 2, 3, 4};
    int scores[..];
    array_push(scores, 90);
    array_push(scores, 72);
    array_push(scores, 85);

    print("%.1f %.1f", average(fixed), average(scores));
    print("%.1f", average(fixed[1:3]));   // elements 1 and 2
    return 0;
}
```

```text
2.5 82.3
2.5
```

`a[i:j]` is a slice of elements `i` up to, but not including, `j`; either
bound can be left out (`a[2:]`, `a[:3]`). `new int[n]` allocates a zeroed
slice of `n` elements.

### Maps

`V name[K]` declares a **map** from keys of type `K` to values of type `V`:
`int counts[string]` maps strings to ints. Keys can be integers, `char`,
`bool`, enums, `string` or `Bytes`.

```c
struct Player { string name; int hp; };

int main() {
    int counts[string];
    string words[] = string_split("the cat saw the dog and the cat", " ");
    for (string w : words) {
        if (!map_has(counts, w)) counts[w] = 0;
        counts[w]++;
    }
    for (string w : counts) print("%s %d", w, counts[w]);

    Player players[int];
    players[7] = Player{ .name = "ann", .hp = 10 };
    players[7].hp -= 3;                  // updates the entry in place
    print("%s has %d hp", players[7].name, players[7].hp);

    int hp;
    if (!map_get(counts, "bird", &hp)) print("no bird");
    try {
        print("%d", counts["bird"]);
    } catch (error e) {
        print("caught: %s", e.message);
    }
    return 0;
}
```

```text
the 3
cat 2
saw 1
dog 1
and 1
ann has 7 hp
no bird
caught: key "bird" is not in the map
```

- `m[k] = v` adds a key or replaces its value. Reading a key that is not in
  the map is an error, so check first with `map_has`, or use `map_get`, which
  returns `false` instead.
- `for (K k : m)` visits the keys in the order they were added. Adding or
  removing keys inside that loop is an error; changing values is fine.
- `map_remove(m, k)` and `map_clear(m)` remove keys, and `m.len` counts them.
- Like a dynamic array, a map is shared, not copied, when you assign it or
  pass it to a function. A function that returns one needs a `typedef`
  (`typedef int Counts[string];`).
- Entries move as a map grows, so you cannot take the address of one
  (`&players[7]` is a load-time error). Store pointers in the map
  (`Player *players[int]`) when you need to share entries.

## Strings

A `string` is immutable UTF-8 text. `+` joins strings, `==` and `<` compare
their contents, `s.len` is the length in bytes, and `s[i:j]` is a substring.
A `for` loop over a string visits its characters:

```c
int main() {
    string word = "naïve";
    string shout = string_to_upper(word) + "!";
    int letters = 0;
    for (char c : word) letters++;
    print("%s: %d bytes, %d characters, starts with %s", shout, word.len,
          letters, word[0:2]);
    return 0;
}
```

```text
NAïVE!: 6 bytes, 5 characters, starts with na
```

To build text out of many pieces, use `format`, which returns what `print`
would write, or a `StringBuilder`. The [library reference](STDLIB.md#strings)
lists the string functions.

### Binary data

`Bytes` holds binary data: an immutable sequence of bytes that, unlike a
`string`, is not text. `to_bytes(value)` turns any plain-data value (numbers,
`bool`, `char`, enums, and structs and arrays of those) into its bytes, and
`from_bytes(data, &value)` turns them back. A `BytesBuilder` joins pieces:

```c
struct Record {
    int id;
    double score;
    bool active;
};

Bytes save(const Record records[]) {
    BytesBuilder bb;
    for (Record r : records) bb_append(&bb, to_bytes(r));
    return bb_to_bytes(&bb);
}

bool load(Bytes data, Record out[..]) {
    int n = sizeof(Record);
    if (data.len % n != 0) return false;
    for (int i = 0; i < data.len; i += n) {
        Record r;
        if (!from_bytes(data[i:i + n], &r)) return false;
        array_push(out, r);
    }
    return true;
}

int main() {
    Record records[2] = { {1, 9.5, true}, {2, 7.0, false} };
    Bytes data = save(records);
    print("%d bytes: %s", data.len, bytes_to_hex(data[0:16]));
    Record loaded[..];
    if (load(data, loaded)) print("loaded %d, second score %.1f", loaded.len, loaded[1].score);
    return 0;
}
```

```text
48 bytes: 01000000000000000000000000002340
loaded 2, second score 7.0
```

The bytes are the value's C layout in little-endian order, the same on every
platform, so a host application can copy them straight into its own C struct.
`from_bytes` returns `false` for bytes that are not a valid value, such as a
`bool` byte other than 0 or 1, and then leaves the value unchanged. Data of
the wrong length is an error. `string_to_bytes`, `bytes_to_string` and
`bytes_to_hex` convert between bytes and text.

## Errors

A failure at run time (an index out of range, a `NULL` pointer, an overflow,
a failed `assert`) **throws an error**. So can a program, with `throw`. The
`error` type is a built-in struct with a `message`, a `code` and a `trace`.

```c
int parse_age(string text) {
    int age = 0;
    if (!parse_int(text, &age) || age < 0) {
        throw error{ .message = format("'%s' is not an age", text), .code = 2 };
    }
    return age;
}

int main() {
    string inputs[3] = {"42", "old", "7"};
    for (string s : inputs) {
        try {
            print("age %d", parse_age(s));
        } catch (error e) {
            print("skipped: %s (code %d)", e.message, e.code);
        }
    }
    int nums[3] = {1, 2, 3};
    int i = 3;
    try {
        print("%d", nums[i]);
    } catch (error e) {
        print("%s", e.message);
    }
    return 0;
}
```

```text
age 42
skipped: 'old' is not an age (code 2)
age 7
index 3 is out of range for an array of length 3
```

An error that nothing catches stops the program. The `easyc` tool prints its
message and the call stack, then exits with status 70.

## Cleaning up with `defer`

`defer` runs a statement when the enclosing block ends, however it ends: at
the closing brace, through `return` or `break`, or because of an error.
Deferred statements run in reverse order. Use `defer` to release things that
the garbage collector does not manage, such as files and other resources an
application provides:

```c
void step(string name) {
    print("start %s", name);
    defer print("end %s", name);
    if (name == "bad") {
        throw error{ .message = "step failed", .code = 1 };
    }
    print("working on %s", name);
}

int main() {
    try {
        step("good");
        step("bad");
    } catch (error e) {
        print("caught: %s", e.message);
    }
    return 0;
}
```

```text
start good
working on good
end good
start bad
end bad
caught: step failed
```

### Arenas

Data that lives for one step of a program, such as one frame of a game or one
request, can come from an **arena** instead of the collector.
`new(arena) T` and `new(arena) T[n]` allocate from it, and `arena_reset`
releases everything allocated from it at once. Allocating from an arena is
cheaper than `new`, and the memory is released when you say so rather than
when the collector runs:

```c
struct Particle {
    double x;
    double speed;
};

double simulate(Arena *arena, int count) {
    Particle ps[] = new(arena) Particle[count];
    double sum = 0;
    for (int i = 0; i < count; i++) {
        ps[i].speed = i;
        ps[i].x += ps[i].speed * 0.5;
        sum += ps[i].x;
    }
    return sum;
}

int main() {
    Arena *arena = arena_create(0);
    defer arena_destroy(arena);
    for (int frame = 1; frame <= 3; frame++) {
        arena_reset(arena);              // free last frame's particles
        print("frame %d: %.1f", frame, simulate(arena, frame * 10));
    }
    Particle *p = new(arena) Particle;
    arena_reset(arena);
    try {
        print("%.1f", p->x);
    } catch (error e) {
        print("caught: %s", e.message);
    }
    return 0;
}
```

```text
frame 1: 22.5
frame 2: 95.0
frame 3: 217.5
caught: arena memory was used after arena_reset or arena_destroy
```

Using memory after its arena was reset or destroyed is an error, never a
crash or a read of someone else's data. Arena memory may hold strings, dynamic
arrays and pointers to other objects, and other objects may point into it.
`arena_create(n)` takes the size in bytes of the blocks the arena allocates
from (0 picks a default); it is only a tuning hint.

## Function pointers

A function's name can be used as a value. Give function pointer types a name
with `typedef`:

```c
typedef int (*Op)(int, int);

int add(int a, int b) { return a + b; }
int mul(int a, int b) { return a * b; }

int fold(const int values[], Op op, int start) {
    int acc = start;
    for (int v : values) acc = op(acc, v);
    return acc;
}

int main() {
    int xs[4] = {1, 2, 3, 4};
    print("%d %d", fold(xs, add, 0), fold(xs, mul, 1));
    return 0;
}
```

```text
10 24
```

Function pointers do not capture variables: EasyC has no closures.

When a callback needs data of its own, do what C APIs do with a
`void *user_data` argument: pass an id, and keep the data in a map keyed by
it. Here `add_button` stands in for a native function of the host, which
would call `clicked` with the button's id whenever it is clicked:

```c
struct Button { string label; int clicks; };
Button buttons[int];

typedef void (*Handler)(int id);

// Stands in for a host native that stores the handler and calls it with the
// id when the button is clicked.
int next_id = 100;
int add_button(Handler h) { next_id++; return next_id; }

void clicked(int id) {
    buttons[id].clicks++;
    print("%s clicked %d times", buttons[id].label, buttons[id].clicks);
}

int main() {
    for (int i = 0; i < 3; i++) {
        int id = add_button(clicked);
        buttons[id] = Button{ .label = format("button %d", i) };
    }
    clicked(102);
    clicked(102);
    return 0;
}
```

```text
button 1 clicked 1 times
button 1 clicked 2 times
```

## Programs in several files

There is no preprocessor and there are no header files. A file shares
declarations by marking them `export`, and another file uses them with
`import`:

```c
// geometry.ec
export struct Point { double x; double y; };

export double distance(Point a, Point b) {
    return hypot(b.x - a.x, b.y - a.y);
}
```

```c
// main.ec
import "geometry";

int main() {
    Point a = { .x = 0.0, .y = 0.0 };
    Point b = { .x = 3.0, .y = 4.0 };
    print("%g", distance(a, b));
    return 0;
}
```

```text
$ easyc main.ec
5
```

Import paths are relative to the importing file, and `.ec` is added when the
path has no extension; `easyc -I DIR` adds more places to look. Everything a
file does not export stays private to it. Each file is loaded once, however
many files import it.

`main` can also receive the command-line arguments that follow the file name:

```c
int main(string args[]) {
    for (string a : args) print("argument: %s", a);
    return args.len;
}
```

## Where to go next

- The [standard library reference](STDLIB.md) lists every function available
  to programs.
- The [language specification](EasyC%20Language%20Specification.md) defines
  the details this guide skips.
- [`EMBEDDING.md`](EMBEDDING.md) shows how to run EasyC inside a C or C++
  application and give scripts functions and types of your own, and
  [`examples/`](../examples/README.md) has complete applications that do so.
- The [README](../README.md) covers the command-line options, the debugger, the
  WebAssembly build and editor support.
