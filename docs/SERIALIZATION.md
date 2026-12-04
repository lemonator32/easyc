# Design: serialization of plain data

*Status: proposed, December 2026.*

This note answers open question 8 of the implementation plan: "There is no
`void *` or `byte *` aliasing. Decide whether a checked conversion of a
plain-data struct to a `byte[]` view is wanted."

The short answer: no view, and not `byte[]`. A script converts plain-data
values to and from bytes by copying, and the bytes are carried in a
`string`.

## What scripts need

Scripts have no I/O of their own, so bytes matter only when they go to or
come from the host: a save slot, a network message, a record in a file the
host reads, a hash. The [isolation guidance](EMBEDDING.md#isolation-and-capabilities)
already recommends natives such as `save_slot(int n, string data)`. Today a
script has no way to turn its data into such a `data` string other than
formatting it as text and parsing it back.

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

## Strings already hold bytes

A `string` is an immutable, length-carrying byte sequence. It is compact,
substrings share their parent's buffer, `s[i]` already yields a `byte`, and
`"\x00\xff"` escapes already produce arbitrary bytes. Text that is not valid
UTF-8 is handled safely: `for (char c : s)` decodes invalid sequences as
U+FFFD. Strings already cross the C API with their length (`ec_push_string`,
`ec_to_string`), and they may contain NUL bytes.

So the carrier exists. The spec only needs to say so plainly: a string is a
sequence of bytes, usually UTF-8 text. Go's `string` works the same way.

## Design

### `to_bytes` and `from_bytes`

Two built-in functions, generic over plain-data types like `sizeof`:

```c
string to_bytes(T value)             // T: any plain-data type
bool   from_bytes(string data, T *out)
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

### `sb_append_byte`

```c
void sb_append_byte(StringBuilder *sb, byte b)
```

This appends one raw byte. (`sb_append_char` appends a code point encoded as
UTF-8, so it cannot write a byte above 0x7F.) Together with `s[i]`, it lets a
script write formats that are not struct images: big-endian fields,
variable-length integers, length-prefixed strings.

### Example

```c
struct Record { int id; double score; bool active; };

string save(const Record recs[]) {
    StringBuilder sb;
    for (Record r : recs) sb_append(&sb, to_bytes(r));
    return sb_to_string(&sb);
}

bool load(string data, Record out[..]) {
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

`data[i:i + n]` shares `data`'s buffer, so decoding copies nothing but the
records.

### What is deliberately missing

- **Structs with strings, dynamic arrays or pointers.** They have no fixed
  layout, and a format for them needs decisions (length prefixes, versions,
  sharing) that belong to the script. `sb_append_byte` and `to_bytes` on the
  fixed parts are enough to write one.
- **Versioning.** A struct image changes when the struct does. Scripts that
  need to read old data should write a version number first.
- **A big-endian mode.** It can be written with `sb_append_byte` and shifts.
  Add it when a script needs it.

## Spec and API changes

- Spec §3.7: a string is an immutable sequence of bytes, usually UTF-8 text;
  `\x` escapes and `from_bytes` input may hold any bytes, and iterating as
  `char` decodes invalid UTF-8 as U+FFFD.
- Spec §6.2 and `STDLIB.md`: `to_bytes`, `from_bytes`, `sb_append_byte`.
- Plan question 8: settled by this note.
- No C API change: hosts already exchange such strings, with their length.
- **JavaScript API (follow-up).** The JS wrapper decodes every EasyC string
  as UTF-8 text (`TextDecoder` in `wasm/easyc.mjs`), which would corrupt
  binary data. It needs to accept a `Uint8Array` where a string is expected,
  and to give a way to receive a string as a `Uint8Array`. That is a separate
  change with its own small design.

## Implementation steps

1. Checker: `to_bytes` and `from_bytes` as built-ins over plain-data types,
   reusing `sizeof`'s check and its error message.
2. Compiler and VM: one instruction each, taking a descriptor of the type's
   scalars and their C offsets. This is the same flattening `flatten_c`
   already does for host structs (`src/api/embed.c`); move it where both can
   use it. `from_bytes` validates every field before it stores any.
3. `sb_append_byte` in `src/vm/stdlib.c`.
4. Tests: every scalar kind, nested structs and arrays, padding, NaN bits,
   round trips, each invalid-value case leaving `*out` unchanged, wrong
   lengths, and a host test that `memcpy`s `to_bytes` output into the
   matching C struct.
5. Documentation: spec §3.7 and §6.2, `STDLIB.md`, a short section in
   `GUIDE.md`, the plan, and this note.

## Decisions for review

1. Bytes live in `string`; no packed `byte[]` and no byte view.
2. The encoding is the C layout in little-endian order, with zero padding.
3. A wrong length throws; an invalid value makes `from_bytes` return `false`.
4. Only plain-data types; no built-in format for strings, arrays or pointers.
5. The JavaScript binary-data support is a separate follow-up.
