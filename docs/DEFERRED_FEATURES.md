# Design: the deferred features

*Status: approved, December 2026. Maps are implemented.*

This note answers open question 9 of the implementation plan: "`any` or sum
types for generic host values, a map type, closures for callbacks, and
unions. Revisit once the embedded example shows whether typed handles and
function pointers are enough." It also answers the open question in spec
§1.3 about `any` and sum types.

## Summary

| Feature | Decision |
| --- | --- |
| Map type | **Add it**, as a built-in container like the dynamic array: `int ages[string];` |
| Closures | **Keep deferred.** Callbacks take an id and look their data up in a map |
| Unions and sum types | **Keep deferred.** Use a struct with an enum tag; revisit as one checked, tagged union |
| `any` | **Drop.** It weakens the static checking the language is built on, and nothing needs it |

## The evidence, and its limits

The example applications contain 178 lines of script and none of them
needed a workaround for any of these features. That is weak evidence. The
examples were written around the features that existed, and they are small.
Where they touch these features, this is what they show:

- **Callbacks.** The robot's `when_low(2, low_battery)` passes a plain
  function, which reads globals. One robot needs no per-callback context.
  A host with many objects (buttons, timers, entities) would need it.
- **Generic values.** The scheduler's agents exchange messages as strings
  and parse them with `parse_int`. Typed messages are now possible with
  `to_bytes` and `from_bytes`, without `any`.
- **Lookup by key.** The warehouse script finds items through the host
  (`item_at(i)`), so it never keeps a table of its own. A script that does
  (counting, caching, indexing by name) has only arrays and linear search.

Lua, Wren and Janet, the languages EasyC is compared with, all have a map
(Lua's tables are its only data structure). Scripts for configuration, game
state and text processing reach for one early. So the decision on maps
rests on general scripting experience rather than on the examples; the
others rest on their cost, below.

## Maps

### Declaring

A map is declared with its key type in the array suffix, as a dynamic array
is declared with `..`:

```c
int ages[string];          // string -> int
Player *by_id[int];        // int -> Player *
Kind kinds[char];
```

Like a dynamic array, a map is a **reference type**: assignment and passing
share the same map, and the zero value is a new empty map. A function that
returns one uses a `typedef`, as for dynamic arrays:

```c
typedef int Counts[string];
Counts count_words(const string words[]) { ... }
```

The suffix rule of spec §3.2 stays: one suffix per declarator. A map whose
values are arrays or maps wraps them in a struct, as an array of arrays
does. Type names are known before declarations are parsed (§3.2), so
`int a[N]` with a constant `N` and `int m[K]` with a type `K` cannot be
confused.

### Operations

| Expression | Meaning |
| --- | --- |
| `m[k] = v` | insert `k`, or replace its value |
| `m[k]` | the value for `k`; **throws an `error` if `k` is missing** |
| `m[k].hp -= 1`, `m[k]++` | update an existing entry; throws if `k` is missing |
| `m.len` | the number of entries |
| `bool map_has(m, k)` | whether `k` is present |
| `bool map_get(m, k, T *out)` | stores the value in `*out` and returns `true`, or returns `false` |
| `bool map_remove(m, k)` | removes `k`; returns whether it was present |
| `void map_clear(m)` | removes every entry |
| `for (K k : m)` | the keys, in insertion order |

A missing key throws, as an index out of range does, so a mistyped key is
reported where it happens instead of reading as 0. Counting therefore needs
one more line than in Go:

```c
int counts[string];
for (string w : words) {
    if (!map_has(counts, w)) counts[w] = 0;
    counts[w]++;
}
for (string w : counts) print("%s %d", w, counts[w]);
```

### Keys

Keys may be integers, `char`, `bool`, enums, `string` and `Bytes`: the types
whose `==` compares values and never fails. Not allowed:

- **Floating-point keys:** NaN is not equal to itself, and `0.0 == -0.0`
  while their bits differ.
- **Structs:** they may be added later for plain-data structs, which have
  `==`.
- **Pointers:** a map keyed by object identity is useful, but it would keep
  every key alive and invites keys that point into arrays that later change.
  It can be added later.

### Order and iteration

Iteration visits keys in **insertion order**. Order is part of a program's
output, so it must be the same on every platform and every run, whatever
the hash function does. Replacing a value keeps its key's position;
removing a key and inserting it again moves it to the end.

Adding or removing a key while a `for` loop iterates over the map throws an
`error` at the loop's next step. Replacing values is allowed. Each map
counts its structural changes, and the loop compares the count.

### Addresses

A map's entries move when it grows or is compacted, so **no address of a
map element can be taken**:

- `&m[k]`, `&m[k].field` and slicing an array inside an entry are load-time
  errors.
- Passing `m[k].arr` where a slice is expected is too, since that slices it.
- Reading, assigning and updating entries in place (`m[k].hp -= 1`) are
  allowed, because the compiler looks the entry up and reads or writes it
  in one step.

To share an entry, store a pointer in the map: `Player *players[int]`.

### Representation

A map is one heap object (`OBJ_MAP`):

- A dense array of entries in insertion order, each holding a key slot and
  the value's slots, with a flag for removed entries.
- A hash index of 32-bit entry numbers with open addressing.
- The value layout, so the collector traces keys and values exactly as it
  traces a dynamic array's elements.

Removal marks the entry removed. When removed entries make up half of the
array, the next growth compacts it, keeping the order. Memory counts against
`memory_limit` like any heap object.

### Hashing and resource limits

The instruction budget is charged at calls and loop iterations, so one map
operation counts as one step however long it takes. With a predictable hash
function, a script could choose keys that all collide. Each insert would
then cost time proportional to the map's size, while the budget saw one step
per insert. That would let an untrusted script run far longer than
`instruction_limit` allows.

So keys are hashed with a seeded hash (SipHash-1-3), whose seed the script
cannot learn:

- **Where the seed comes from:** a new `ec_Config` field, `hash_seed`. The
  core library has no source of randomness of its own, so if the host leaves
  it 0, the state derives a seed from its own address and a counter.
- **What hosts running untrusted scripts should do:** set `hash_seed` from
  a real random source. `EMBEDDING.md`'s isolation section will say so.
- **Effect on behaviour:** none. Insertion order makes the seed invisible to
  output.

### Display, errors and the API

- The REPL shows a map as `{"bob": 42, "ann": 7}` in insertion order,
  abbreviated like arrays.
- Errors name the key: `key "carol" is not in the map`. Long keys are
  shortened, and `Bytes` keys are shown in hexadecimal.
- **Maps do not cross the C API or the JavaScript API**, as dynamic arrays
  do not. A host that needs a table exposes natives over its own.

## Closures: keep deferred

A closure would let a script register a callback that carries its own data:

```c
for (int i = 0; i < 3; i++) on_click(button(i), () => print("clicked %d", i));
```

**What closures would cost:**

- A function pointer is one slot holding a reference to compiled code,
  compared by identity. A closure is a heap object holding the code and the
  captured variables. Function pointers would become collected objects, and
  every callback a host keeps would need an `ec_Ref`.
- Function handles, which `FUNCTION_HANDLES.md` promises need no reference
  and stay valid until `ec_free`, could not represent closures. Hosts would
  need a second kind of callback handle.
- Anonymous functions need a syntax that C does not have. Every candidate
  (`[](int x) { ... }`, `(int x) => ...`, nested functions) is new to the C
  developers EasyC is written for.

**The alternative is an id.** A host API that takes callbacks passes an
identifier back to them, and the script keeps the per-callback data in a map:

```c
struct Button { string label; int clicks; };
Button buttons[int];

void clicked(int id) {
    buttons[id].clicks++;
    print("%s clicked", buttons[id].label);
}

export void setup() {
    for (int i = 0; i < 3; i++) {
        int id = add_button(format("button %d", i), clicked);   // host native
        buttons[id] = Button{ .label = format("button %d", i) };
    }
}
```

This is how C callback APIs pass context (`void *user_data`), so it is
familiar. Maps make it convenient. Closures should come back when a real
host's API cannot be expressed this way.

## Unions and sum types: keep deferred

C programs model variants as a struct with an enum tag and a union. In
EasyC, without a union, the struct holds every variant's fields:

```c
enum ShapeKind { CIRCLE, RECT };
struct Shape { ShapeKind kind; double r; double w; double h; };
```

**What this costs today:** memory for the unused fields, and no check that
code reads the fields of the right variant.

**Why unions are not cheap here:** the collector is precise. Each slot of a
struct holds either a reference or plain bits, never sometimes one and
sometimes the other (plan §4.1). A union whose variants hold strings,
arrays or pointers breaks that rule. The collector would need the tag to
know what to trace, which changes the layout machinery, `ec_to_struct`, and
everything that copies or compares values.

**If they come back,** they should come back once, as a **checked, tagged
union**:

- C's `union` keyword.
- The tag kept by the runtime.
- Reading a variant other than the active one throws, as other checked
  operations do.
- A `switch` over the active variant, required to be exhaustive, like a
  `switch` over an enum.

That one feature serves as both C's union and a sum type. A union of plain
data only would avoid the collector problem and could come first.

## `any`: drop

`any` would hold a value of any type, with a checked cast to get it back.
It is listed for "generic host values", but every case found so far has a
typed answer:

| Need | Typed answer |
| --- | --- |
| A host value whose type is known | its registered type, through typed natives |
| Binary or serialized data | `Bytes`, `to_bytes`, `from_bytes` |
| Configuration and other tables | a map |
| One of a few known types | a struct with an enum tag; a tagged union later |

What `any` would cost:

- It moves type errors from load time to run time, which is the opposite of
  what EasyC offers its users.
- It needs a tagged value representation, so every value inside an `any`
  carries its type at run time.
- It complicates teaching the language.

The C API already has a tagged value for the boundary (`ec_ValueType`), so
hosts do not need `any` in the language. The spec's §11 table and §1.3
question should record `any` as not planned.

## Spec and API changes

- Spec §3.2: the `[K]` suffix. A new §3.6.1 on maps. §6.2: the `map_`
  functions. §11: maps removed from the deferred list, `any` marked "No",
  and the reasons for closures and unions. §1.3: the `any` question
  answered.
- `include/easyc.h` and `EMBEDDING.md`: `ec_Config.hash_seed`, and advice to
  set it for untrusted scripts.
- `STDLIB.md` and `GUIDE.md`: maps, and the callback-with-an-id pattern.
- Plan question 9: settled by this note.

## Implementation steps (maps)

1. Parser: the `[K]` suffix where `K` names a type, in declarations, struct
   fields, parameters and `typedef`s.
2. Checker:
   - the map type and its key-type rules;
   - `m[k]` as an expression and as an assignment target;
   - `.len`, the `map_` built-ins, and `for` over keys;
   - the address rules (no `&m[k]`, no slicing or implicit slices of an
     entry's arrays).
3. VM:
   - `OBJ_MAP` with collector tracing and memory accounting;
   - instructions for lookup (with a missing-key error), insert-or-replace,
     has, get, remove, clear and the iteration step;
   - the change count checked by iteration;
   - seeded SipHash-1-3 and `hash_seed`.
4. REPL display and error messages.
5. Tests:
   - every key type, insertion order across removes and re-inserts;
   - missing keys, and changes during iteration;
   - struct values updated in place, and the address errors;
   - collector stress with string keys and pointer values;
   - the memory limit;
   - a test that inserts many colliding-looking keys to check probing stays
     bounded.
6. A benchmark against a linear-search version and against Lua, Wren and
   Janet tables in `bench/compare`.
7. Documentation as listed above.

## Implementation notes

- **Types.** `TY_MAP` is a one-slot reference with a key and a value type.
  The parser reads `[K]` as a map when `K` starts a type
  (`src/front/parser.c`, `parse_array_suffix`); the checker enforces the key
  rules and the address rules (`in_map_entry` in `src/sema/check.c`).
- **Representation.** `ec_Map` (`src/vm/object.h`, `src/vm/map.c`) keeps its
  entries in an ordinary `ec_Dyn`, the key's slot followed by the value's,
  so the collector traces them like an array's elements. Each module has a
  table of map types (`ec_MapInfo`: the entry layout and how keys compare),
  and a new layout kind, `LK_MAP`, makes zero values allocate empty maps.
- **Removal.** A removed entry is zeroed (so the collector frees what it
  held) and its index slot becomes a tombstone. When the entries are full
  and half of them are removed, the next insert compacts them into a new
  object, keeping the order. Compacting and `map_clear` empty the old
  entries object, so a lookup's location that became stale (in
  `m[k].arr[f()]`, where `f` clears `m`) fails its length check with
  "the map changed while one of its entries was being updated" instead of
  reaching another entry.
- **Code.** `m[k] = v` is one instruction (`MPUT`). Reading and updating
  entries (`m[k].hp -= 1`) look the entry up (`MREF`) and then use the
  ordinary heap loads and stores; for an assignment the right side is
  evaluated first, so it cannot change the map between the lookup and the
  store. The map instructions run out of line (`map_exec` in
  `src/vm/vm.c`): inside the interpreter loop they slowed down unrelated
  instructions.
- **Hashing.** SipHash-1-3 (checked against an independent implementation),
  keyed per state from `ec_Config.hash_seed` or, when that is 0, from
  addresses. Integer keys are hashed as their 8 bytes; a string or `Bytes`
  key caches its hash in its header after first use, in padding that
  64-bit builds already had.
- **Tests.** `tests/lang/maps/` covers every key type, order across removes
  and re-inserts, sharing, struct values updated in place, maps inside
  structs, dynamic arrays, `new` and arenas, iteration errors, missing keys,
  a stale entry location, and 100,000 keys with half removed;
  `tests/lang/errors/maps.ec` the load-time errors; `tests/api/test_api.c`
  the REPL display and that output does not depend on the seed. The map
  tests also pass under AddressSanitizer with `--gc-stress`, and a
  `--mem-limit` run that fills a map ends with the memory-limit error.

## Results

Measured as in [`bench/README.md`](../bench/README.md) (i7-1260P, WSL2,
GCC 13.3 `-O3`), best of 5 runs:

| Benchmark | Time |
| --- | --- |
| `lookup/linear`: 1,000 names among 500 items, 200 times, by linear search | 1.390 s |
| `lookup/map`: the same through a map | 0.014 s |
| `maps` (EasyC / Lua / Wren / Janet) | 0.393 / 0.186 / 0.656 / 0.342 s |

Lua is about twice as fast on `maps`. Its integer hash keeps keys read in
order next to each other in memory, which the seeded hash deliberately does
not. Adding maps slowed the other benchmarks by about 2.5% (geometric
mean), up to 7–10% on `nbody`, through code layout in the interpreter loop
rather than extra work.

## Decisions

Approved as proposed:


1. Add maps; keep closures and unions deferred; drop `any`.
2. Map syntax `V name[K]`, a reference type like the dynamic array, with one
   suffix per declarator.
3. Reading a missing key throws (not a zero value); `map_has` and `map_get`
   test for presence.
4. Keys: integers, `char`, `bool`, enums, `string` and `Bytes`; no floats,
   structs or pointers for now.
5. Insertion-order iteration, and an error if keys are added or removed
   during a loop.
6. No addresses of map elements.
7. Seeded hashing, with `ec_Config.hash_seed` for hosts.
8. Maps do not cross the C or JavaScript APIs.
