# Design: serialization of plain data

*Status: implemented, December 2026.*

This note answers open question 8 of the implementation plan: "There is no
`void *` or `byte *` aliasing. Decide whether a checked conversion of a
plain-data struct to a `byte[]` view is wanted."

The short answer: no view, and not `byte[]`. A script converts plain-data
values to and from bytes by copying, into a new immutable `Bytes` type.

## What scripts need

Scripts have no I/O of their own, so bytes matter only when they go to or
come from the host: a save slot, a network message, a record in a file the
host reads, a hash. The [isolation guidance](EMBEDDING.md#isolation-and-capabilities)
already recommends natives such as `save_slot(int n, string data)`. Today a
script has no way to turn its data into bytes other than formatting it as
text and parsing it back.

Hosts that only need to *share* a struct already can: plain-data structs
cross the API by layout (`ec_to_struct`, `ec_push_struct`). Serialization is
for data that leaves the running script as an opaque blob.

## Why not a `byte[]` view

**A view is impossible.** The VM does not store a struct in its C layout. Every
value takes an 8-byte slot (`src/vm/value.h`), so `struct { byte a; byte b; }`
is two slots, not two bytes. There is no memory a `byte[]` could alias.
`ec_to_struct` converts between the two layouts field by field.

**A view would be unsafe even if it were possible.** The checker and the VM rely
on a `bool` being 0 or 1, an enum holding one of its members, and a `char`
being a valid code point. Writing arbitrary bytes over a struct would create
values the type system rules out.

**`byte[]` costs 8 bytes per byte.** A byte array is an array of 8-byte slots.
Measured with `ec_memory_peak`, `new byte[1000000]` takes 7.98 MB, while a
1,000,000-byte string takes 1 MB (plus a temporary copy while it is built).
Packing small element types would touch every load, store, pointer and slice
instruction.

## A `Bytes` type

Binary data needs a compact container that is not text. A `string` could
hold the bytes (it is compact and may contain any bytes), but a function
called `to_bytes` that returns a `string` reads as a contradiction, and
binary data that looks like text gets printed, compared and decoded as text
by mistake. Binary data gets a type of its own.

`Bytes` is a built-in type: an immutable, length-carrying sequence of bytes.

- `b.len` is its length, `b[i]` is a `byte`, `b[i:j]` is a `Bytes` (a copy
  of that part, as string slices are), and `for (byte x : b)` iterates over it.
- `==` and `!=` compare contents. The zero value is empty.
- There is no `+` and no `print` or `format` conversion. Bytes are built with
  `BytesBuilder` (below) and shown with `bytes_to_hex`.
- A `Bytes` value is never `NULL`. Like `string`, it is a value, not a
  pointer.

The name is capitalized like `StringBuilder` and `Arena`, so it does not take
`bytes` away from scripts as a variable name.

Internally a `Bytes` value is the same object as a string (`OBJ_STRING`), so
it needs no new memory management, and the VM reuses the string
instructions for length, indexing, slicing, iteration and equality. The
difference is entirely in the type checker and at the C API.

## Design

### `to_bytes` and `from_bytes`

Two built-in functions, generic over plain-data types like `sizeof`:

```c
Bytes to_bytes(T value)              // T: any plain-data type
bool  from_bytes(Bytes data, T *out)
```

`to_bytes(v)` returns `sizeof(T)` bytes: `v` in its C layout (declaration
order, natural alignment, the layout `sizeof` and host structs already use),
with every number in **little-endian** byte order and every padding byte 0.

- `bool` is one byte, 0 or 1.
- `char` is its code point as a 4-byte unsigned integer.
- An enum is its value as a 4-byte signed integer.
- `float` and `double` are their IEEE-754 bits, NaN payloads included.

`from_bytes(data, &x)` decodes such bytes into `x`:

- If `data.len != sizeof(T)`, it throws an `error`. The caller chose the
  slice, so a wrong length is a bug in the script, not bad input.
- If a value is invalid, it returns `false` and leaves `*out` unchanged:
  a `bool` byte other than 0 or 1, an enum value that is no member, or a
  `char` that is not a valid code point (above U+10FFFF or a surrogate, the
  rule casts already apply).
- Padding bytes are ignored.
- Otherwise it stores the value and returns `true`, like `parse_int`.

The bytes are the same on every platform, so a save file written on one
machine loads on another. On little-endian hosts (x86, ARM, WebAssembly:
every platform EasyC targets) they are also exactly the host's own C struct,
so the host can copy them with `memcpy`.

### `BytesBuilder`

`BytesBuilder` collects bytes the way `StringBuilder` collects text: a
declared one is empty, and the functions take a pointer to it.

| Function | Effect |
| --- | --- |
| `void bb_append(BytesBuilder *bb, Bytes data)` | appends `data` |
| `void bb_append_byte(BytesBuilder *bb, byte b)` | appends one byte |
| `int bb_len(const BytesBuilder *bb)` | the number of bytes so far |
| `Bytes bb_to_bytes(const BytesBuilder *bb)` | the bytes so far |
| `void bb_clear(BytesBuilder *bb)` | removes all the bytes |

With `b[i]` for reading, `bb_append_byte` lets a script write formats that are
not struct images: big-endian fields, variable-length integers,
length-prefixed text.

### Text and bytes

Converting between the two is explicit:

| Function | Effect |
| --- | --- |
| `Bytes string_to_bytes(string s)` | the bytes of `s` (its UTF-8 encoding) |
| `bool bytes_to_string(Bytes b, string *out)` | the text, or `false` if `b` is not valid UTF-8 |
| `string bytes_to_hex(Bytes b)` | lowercase hexadecimal, for printing and debugging |

Neither conversion copies. Both types share the same representation, so each
returns a value over the same buffer.

### Example

```c
struct Record { int id; double score; bool active; };

Bytes save(const Record recs[]) {
    BytesBuilder bb;
    for (Record r : recs) bb_append(&bb, to_bytes(r));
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
```

Each `data[i:i + n]` copies one record's bytes, as a string slice does.

### At the C API

`Bytes` crosses the API as a new value type, so hosts never mistake it for
text:

```c
EC_TYPE_BYTES
ec_Status   ec_push_bytes(ec_State *S, const void *data, size_t len);
const void *ec_to_bytes(const ec_State *S, int index, size_t *len);
```

Native prototypes and exported functions may use `Bytes` parameters and
results, for example `ec_register_native(S, "void save_slot(int n, Bytes data)", ...)`.
As with the other `ec_to_` functions, a value of another type reads as
empty: `ec_to_bytes` of a string, and `ec_to_string` of a `Bytes` value,
give a length of 0. The pointer is valid while the value stays on the stack,
as for strings.

In the JavaScript API, `Bytes` maps to `Uint8Array` in both directions, and
`string` stays a JavaScript string. A distinct type is what makes that
mapping possible: with bytes carried in strings, the wrapper could not tell
binary data from text.

### What is deliberately missing

- **Structs with strings, dynamic arrays or pointers.** They have no fixed
  layout, and a format for them needs decisions (length prefixes, versions,
  sharing) that belong to the script. `bb_append_byte` and `to_bytes` on the
  fixed parts are enough to write one.
- **Versioning.** A struct image changes when the struct does. Scripts that
  need to read old data should write a version number first.
- **A big-endian mode.** It can be written with `bb_append_byte` and shifts.
  Add it when a script needs it.
- **Mutable bytes.** A `byte[]` or `byte[..]` remains available for scratch
  work on small buffers; converting one to `Bytes` can come later if needed.

## Spec and API changes

- Spec §3.1 and a new §3.7 subsection: the `Bytes` type.
- Spec §6.2, `STDLIB.md` and `GUIDE.md`: `to_bytes`, `from_bytes`,
  `BytesBuilder`, and the conversions.
- Spec §10.2, `include/easyc.h` and `EMBEDDING.md`: `EC_TYPE_BYTES`,
  `ec_push_bytes`, `ec_to_bytes`, and `Bytes` in prototypes.
- `wasm/easyc.mjs` and its typings: `Uint8Array` for `Bytes`.
- Plan question 8: settled by this note.

## Implementation steps

1. Checker: the `Bytes` and `BytesBuilder` types; `.len`, indexing, slicing,
   iteration and equality on `Bytes`; `to_bytes` and `from_bytes` as
   built-ins over plain-data types, reusing `sizeof`'s check and its error
   message.
2. Compiler and VM: reuse the string instructions for `Bytes`. Add one
   instruction each for `to_bytes` and `from_bytes`, taking a descriptor of
   the type's scalars and their C offsets. This is the flattening
   `flatten_c` already does for host structs (`src/api/embed.c`); move it
   where both can use it. `from_bytes` validates every field before it
   stores any.
3. Library: the `BytesBuilder` functions (sharing `StringBuilder`'s buffer
   code), `string_to_bytes`, `bytes_to_string` and `bytes_to_hex`.
4. C API: `EC_TYPE_BYTES`, `ec_push_bytes`, `ec_to_bytes`, and a signature
   letter for `Bytes` in natives and calls. The REPL shows a `Bytes` value as
   hexadecimal.
5. JavaScript API: `Uint8Array` in and out, with tests under Node.
6. Tests: every scalar kind, nested structs and arrays, padding, NaN bits,
   round trips, each invalid-value case leaving `*out` unchanged, wrong
   lengths, the conversions with invalid UTF-8, a host test that `memcpy`s
   `to_bytes` output into the matching C struct, and `Bytes` across the API.
7. Documentation: as listed above, the plan, and this note.

## Implementation notes

- `TY_BYTES` is a type of its own in the checker; the compiler gives it the
  string's value kind and layout, so length, indexing, slicing, equality and
  the collector need nothing new. Index and slice errors name `Bytes`
  (a flag on `SIDX` and `SUBSTR`).
- `to_bytes` and `from_bytes` compile to `TOBYTES` and `FROMBYTES`, which
  take a byte image of the type from a per-module table (`ec_CImage` in
  `src/vm/module.h`), built by `cimage_flatten` in `src/compile/compile.c`.
  The C layout comes from `ec_ty_c_layout`, which `sizeof` now shares. The
  host-struct flattening in `src/api/embed.c` was left as it is: it also
  reports registration errors, and merging the two was not needed.
- `BytesBuilder` reuses `StringBuilder`'s buffer code, and `string_to_bytes`
  and `bytes_to_string` return the same object without copying.
- `EC_TYPE_BYTES` is appended to `ec_ValueType`, so existing values keep
  their numbers. The signature letter for `Bytes` is `B`.

## Decisions

Approved as proposed:


1. Binary data gets its own immutable type, `Bytes`, sharing the string
   representation; no packed `byte[]` and no byte view.
2. The encoding is the C layout in little-endian order, with zero padding.
3. A wrong length throws; an invalid value makes `from_bytes` return `false`.
4. Only plain-data types; no built-in format for strings, arrays or pointers.
5. `Bytes` crosses the C API as its own value type, and the JavaScript API
   as `Uint8Array`.
