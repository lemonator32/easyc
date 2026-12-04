# EasyC standard library

Every EasyC program can use the functions on this page without an `import`.
They are ordinary functions known to the type checker, not macros. A few of
them (marked *built-in*) accept more than one argument type, which a function
written in EasyC cannot do. Built-in functions cannot be used as function
pointer values; wrap one in a function of your own if you need that.

A failure that the description calls an *error* throws an `error`, which a
script can catch with `try`/`catch` (see [the guide](GUIDE.md#errors)).

The host application may register more functions, types and constants of its
own; see [`EMBEDDING.md`](EMBEDDING.md).

- [Output and formatting](#output-and-formatting): `print`, `format`, `to_string`
- [Assertions](#assertions): `assert`
- [Numbers](#numbers): `abs`, `min`, `max`, `clamp`, `wrapping_add`, `wrapping_sub`, `wrapping_mul`, math functions, `M_PI`, `M_E`
- [Dynamic arrays and slices](#dynamic-arrays-and-slices): `array_push`, `array_pop`, `array_insert`, `array_remove`, `array_clear`, `copy`
- [Maps](#maps): `map_has`, `map_get`, `map_remove`, `map_clear`
- [Strings](#strings): `string_find`, `string_contains`, `string_starts_with`, `string_ends_with`, `string_compare`, `string_trim`, `string_to_upper`, `string_to_lower`, `string_replace`, `string_repeat`, `string_split`, `string_join`
- [Parsing](#parsing): `parse_int`, `parse_double`
- [StringBuilder](#stringbuilder): `sb_append`, `sb_append_char`, `sb_appendf`, `sb_len`, `sb_to_string`, `sb_clear`
- [Bytes](#bytes): `to_bytes`, `from_bytes`, `bb_append`, `bb_append_byte`, `bb_len`, `bb_to_bytes`, `bb_clear`, `string_to_bytes`, `bytes_to_string`, `bytes_to_hex`
- [Arenas](#arenas): `arena_create`, `arena_reset`, `arena_destroy`
- [Predefined constants](#predefined-constants): `M_PI`, `M_E`, and the `easyc` tool's `HOST_` constants

## Output and formatting

### `void print(format, ...)` *(built-in)*

Formats its arguments like C's `printf` and writes the result followed by a
newline. In the `easyc` command-line tool the output goes to standard output
(or nowhere with `--no-io`); an embedding host decides where it goes.

```c
print("%s has %d health", name, health);
print("%.2f%%", 99.5);                    // 99.50%
```

The format must be a string literal, so the checker can compare it with the
arguments when the program loads. To print a string held in a variable, use
`print("%s", text)`.

A conversion is `%`, then optional flags, an optional width, an optional
`.precision`, and one of these letters:

| Conversion | Argument | Output |
| --- | --- | --- |
| `%d`, `%i` | any integer type | signed decimal |
| `%u` | any integer type | unsigned decimal |
| `%x`, `%X`, `%o` | any integer type | hexadecimal (lower or upper case), octal |
| `%f`, `%F` | `float` or `double` | fixed-point (6 decimals by default) |
| `%e`, `%E` | `float` or `double` | exponent form |
| `%g`, `%G` | `float` or `double` | the shorter of `%f` and `%e` |
| `%s` | `string` or `bool` | the text, or `true`/`false`; a precision limits the length |
| `%c` | `char` | the character, encoded as UTF-8 |
| `%%` | none | a literal `%` |

The flags are those of C: `-` (left-align), `+` (always show a sign), space
(a space in place of a `+`), `0` (pad with zeros) and `#` (alternate form,
such as `0x` before hexadecimal). C's length modifiers (`%ld`, `%zu`) are not
needed, because `%d` accepts every integer type, and `*` widths are not
supported. Enum values are printed with a cast: `print("%d", (int)color)`.

```c
print("[%5.2f|%-4d|%04x|%c]", 3.14159, 7, 255, 'A');   // [ 3.14|7   |00ff|A]
print("%+.3e", 12345.678);                            // +1.235e+04
```

### `string format(format, ...)` *(built-in)*

Same as `print`, but returns the text instead of writing it, with no newline
added.

```c
string label = format("%s #%d", "item", 7);   // "item #7"
```

### `string to_string(value)` *(built-in)*

Converts a number, `bool`, `char` or `string` to text.

- Integers are written in decimal.
- `float` and `double` values use the shortest form that reads back as the
  same value. Whole numbers keep a `.0` (`"3.0"`), and very large or small
  values use an exponent (`"1e+20"`).
- `bool` gives `"true"` or `"false"`, and a `char` gives the character itself.

```c
to_string(42)         // "42"
to_string(1.0 / 3.0)  // "0.3333333333333333"
to_string(true)       // "true"
```

## Assertions

### `void assert(bool condition, string message)` *(built-in)*

Throws an error if `condition` is false. The message is optional; with one,
the error reads `assertion failed: message`.

```c
assert(balance >= 0, "balance must not go negative");
```

## Numbers

### `abs(x)`, `min(a, b)`, `max(a, b)`, `clamp(x, lo, hi)` *(built-in)*

These work with any numeric type. When the arguments have different types,
they are converted to a common type as arithmetic would (`min(3, 2.5)` is a
`double`), and the result has that type.

- `abs` of the most negative integer (`abs(-2147483648)` for an `int`) is an
  overflow error, like any other overflowing arithmetic. `abs` of an unsigned
  value is rejected when the program loads, because it would do nothing.
- `clamp(x, lo, hi)` is `min(max(x, lo), hi)`: `lo` should not be greater than
  `hi`.

### `wrapping_add(a, b)`, `wrapping_sub(a, b)`, `wrapping_mul(a, b)` *(built-in)*

Integer arithmetic that wraps around on overflow instead of throwing an
error. The result has the arguments' (common) type. Use these for hashes,
checksums and random number generators, where wrapping is intended.

```c
uint h = 2166136261;
h = wrapping_mul(h ^ (uint)c, (uint)16777619);   // FNV-1a step
wrapping_add(2147483647, 1)                      // -2147483648
```

### Math functions

These take and return `double`, and behave like their C `<math.h>`
counterparts: they return NaN or infinity where C does (`sqrt(-1.0)` is NaN)
instead of throwing errors.

| Function | Result |
| --- | --- |
| `sqrt(x)` | square root |
| `pow(x, y)` | `x` raised to the power `y` |
| `exp(x)`, `log(x)`, `log10(x)`, `log2(x)` | e<sup>x</sup> and logarithms (natural, base 10, base 2) |
| `sin(x)`, `cos(x)`, `tan(x)` | trigonometric functions, in radians |
| `asin(x)`, `acos(x)`, `atan(x)` | their inverses |
| `atan2(y, x)` | the angle of the point (x, y) |
| `hypot(x, y)` | the length of the vector (x, y) |
| `floor(x)`, `ceil(x)`, `trunc(x)` | rounding down, up, and toward zero |
| `round(x)` | rounding to the nearest integer, halves away from zero (`round(2.5)` is `3.0`) |
| `fmod(x, y)` | the remainder of `x / y`, with the sign of `x` |
| `bool is_nan(x)`, `bool is_inf(x)` | whether `x` is NaN, or positive or negative infinity |

The rounding functions return a `double`. Convert with a cast, such as
`(int)floor(x)`; a cast whose value does not fit the target type is an error.

`M_PI` and `M_E` are `double` constants for π and e.

## Dynamic arrays and slices

These functions take a dynamic array (`T name[..]`). An index argument can be
any integer type.

| Function | Effect |
| --- | --- |
| `void array_push(xs, value)` | appends `value` |
| `T array_pop(xs)` | removes and returns the last element; an error if `xs` is empty |
| `void array_insert(xs, i, value)` | inserts `value` before position `i`, which may be from `0` to `xs.len` (the end) |
| `void array_remove(xs, i)` | removes the element at `i` and moves the later elements down |
| `void array_clear(xs)` | removes every element |

An index out of range is an error. Growing or shrinking a dynamic array
makes slices taken from it earlier (`xs[a:b]`) invalid: using one afterwards
is an error.

```c
int xs[..] = {1, 2, 3};
array_push(xs, 4);       // {1, 2, 3, 4}
array_insert(xs, 0, 0);  // {0, 1, 2, 3, 4}
array_remove(xs, 2);     // {0, 1, 3, 4}
int last = array_pop(xs);  // 4; xs is {0, 1, 3}
```

### `void copy(dst, src)` *(built-in)*

Copies every element of `src` into the start of `dst`. Both are arrays,
slices or dynamic arrays with the same element type, and `dst` must be at
least as long as `src`, otherwise it is an error. The two may overlap, as
with C's `memmove`.

```c
int a[5] = {1, 2, 3, 4, 5};
copy(a[1:], a[0:4]);     // a is {1, 1, 2, 3, 4}
```

## Maps

These functions take a map (`V name[K]`, see the
[guide](GUIDE.md#maps)). A key argument must convert to the map's key type.

| Function | Effect |
| --- | --- |
| `bool map_has(m, key)` *(built-in)* | whether `key` is in the map |
| `bool map_get(m, key, V *out)` *(built-in)* | stores the value of `key` in `*out` and returns `true`, or returns `false` and leaves `*out` unchanged |
| `bool map_remove(m, key)` *(built-in)* | removes `key`; returns whether it was there |
| `void map_clear(m)` *(built-in)* | removes every key |

`m[key]` reads a value and is an error if the key is missing; `m[key] = v`
adds or replaces it. `m.len` is the number of keys, and `for (K k : m)` visits
them in the order they were added. Adding or removing keys while such a loop
runs is an error.

```c
int stock[string];
stock["bolt"] = 4;
stock["nut"] = 10;
stock["bolt"] += 2;              // 6
int n;
bool found = map_get(stock, "washer", &n);   // false; n unchanged
map_remove(stock, "nut");        // true
```

## Strings

A `string` is immutable UTF-8 text. Positions and lengths are counted in
bytes, like `s.len` and `s[i]`, not in characters. These functions return new
strings and never change their arguments.

| Function | Result |
| --- | --- |
| `int string_find(string s, string part)` | the byte position of the first `part` in `s`, or `-1` |
| `bool string_contains(string s, string part)` | whether `part` occurs in `s` |
| `bool string_starts_with(string s, string prefix)` | whether `s` begins with `prefix` |
| `bool string_ends_with(string s, string suffix)` | whether `s` ends with `suffix` |
| `int string_compare(string a, string b)` | `-1`, `0` or `1` as `a` sorts before, equal to or after `b`, comparing bytes (the order of `<` on strings) |
| `string string_trim(string s)` | `s` without leading and trailing ASCII whitespace (space, tab, newline, carriage return, vertical tab, form feed) |
| `string string_to_upper(string s)`, `string string_to_lower(string s)` | `s` with ASCII letters changed to upper or lower case; other characters are kept as they are |
| `string string_replace(string s, string from, string to)` | `s` with every occurrence of `from` replaced by `to`, from left to right; an error if `from` is empty |
| `string string_repeat(string s, int count)` | `count` copies of `s` joined together; an error if `count` is negative |
| `string[..] string_split(string s, string sep)` | the parts of `s` between occurrences of `sep`, including empty parts (splitting `""` gives one empty string); an error if `sep` is empty |
| `string string_join(const string parts[], string sep)` | the parts with `sep` between each pair |

A result longer than the maximum string length (2 GiB) is an error.

```c
string parts[..] = string_split("x,y,,z", ",");   // {"x", "y", "", "z"}
string line = string_join(parts, "|");           // "x|y||z"
string_find("naïve", "v")                         // 4: "ï" is two bytes
```

## Parsing

### `bool parse_int(string s, int *out)`

If `s` is a decimal integer that fits in an `int`, stores it in `*out` and
returns `true`. Otherwise it returns `false` and leaves `*out` unchanged. The
text may start with `+` or `-`, and must contain nothing else: no spaces, no
`0x` prefix.

### `bool parse_double(string s, double *out)`

The same for a decimal floating-point number: an optional sign, digits with
an optional decimal point (`"5"`, `"2.5"`, `".5"`, `"5."`), and an optional
exponent (`"2.5e3"`). `"inf"` and `"nan"` are not accepted.

```c
int n = 0;
if (!parse_int(text, &n)) {
    throw error{ .message = format("not a number: %s", text), .code = 1 };
}
```

## StringBuilder

`StringBuilder` is a built-in type that collects text piece by piece without
creating a new string for each piece. A declared `StringBuilder` is empty and
ready to use. The functions take a pointer to it.

| Function | Effect |
| --- | --- |
| `void sb_append(StringBuilder *sb, string text)` | appends `text` |
| `void sb_append_char(StringBuilder *sb, char c)` | appends the character `c` |
| `void sb_appendf(StringBuilder *sb, format, ...)` *(built-in)* | appends formatted text, as `format` would produce it |
| `int sb_len(const StringBuilder *sb)` | the length of the text so far, in bytes |
| `string sb_to_string(const StringBuilder *sb)` | the text so far, as a string |
| `void sb_clear(StringBuilder *sb)` | removes all the text, so the builder can be reused |

```c
string csv(const int values[]) {
    StringBuilder sb;
    for (int i = 0; i < values.len; i++) {
        if (i > 0) sb_append_char(&sb, ',');
        sb_appendf(&sb, "%d", values[i]);
    }
    return sb_to_string(&sb);
}
```

Pass a `StringBuilder` by pointer. Once text has been appended, a copy of the
`StringBuilder` value shares its text with the original; use `sb_to_string`
to keep a snapshot.

## Bytes

`Bytes` is a built-in type for binary data: an immutable sequence of bytes.
`b.len` is its length, `b[i]` a `byte`, `b[i:j]` a copy of part of it, and
`for (byte x : b)` iterates over it. `==` and `!=` compare contents, and the
zero value is empty. A `Bytes` value is not text: it cannot be printed or
joined with `+`; use `bytes_to_hex` and `BytesBuilder`.

### `Bytes to_bytes(value)` *(built-in)*

The bytes of a plain-data value (numbers, `bool`, `char`, enums, and structs
and fixed arrays of those): exactly `sizeof` of its type. They are its C
layout (declaration order, natural alignment) with every number in
little-endian byte order and every padding byte 0. A `bool` is one byte, a
`char` its code point in 4 bytes, an enum its value in 4 bytes, and `float`
and `double` their IEEE-754 bits.

```c
to_bytes(1)              // <01 00 00 00>
to_bytes((uint16)258)    // <02 01>
```

### `bool from_bytes(Bytes data, T *out)` *(built-in)*

Decodes bytes written by `to_bytes` into `*out` and returns `true`. If a value
is invalid (a `bool` byte other than 0 or 1, an enum value that is no
member, or a `char` that is not a valid code point), it returns `false` and
leaves `*out` unchanged. Padding bytes are ignored. It is an error if
`data.len` is not `sizeof` of `*out`'s type.

### BytesBuilder

`BytesBuilder` collects bytes the way `StringBuilder` collects text: a
declared one is empty, and the functions take a pointer to it.

| Function | Effect |
| --- | --- |
| `void bb_append(BytesBuilder *bb, Bytes data)` | appends `data` |
| `void bb_append_byte(BytesBuilder *bb, byte b)` | appends one byte |
| `int bb_len(const BytesBuilder *bb)` | the number of bytes so far |
| `Bytes bb_to_bytes(const BytesBuilder *bb)` | the bytes so far |
| `void bb_clear(BytesBuilder *bb)` | removes all the bytes, so the builder can be reused |

### Text and bytes

| Function | Effect |
| --- | --- |
| `Bytes string_to_bytes(string s)` | the bytes of `s` (its UTF-8 encoding) |
| `bool bytes_to_string(Bytes b, string *out)` | stores the text in `*out` and returns `true`, or returns `false` if `b` is not valid UTF-8 |
| `string bytes_to_hex(Bytes b)` | lowercase hexadecimal, two digits per byte |

## Arenas

`Arena` is a built-in handle type: scripts hold `Arena *` values and pass them
to these functions and to `new(arena)` (see
[the guide](GUIDE.md#arenas)).

| Function | Effect |
| --- | --- |
| `Arena *arena_create(int chunk_bytes)` | a new arena that allocates from blocks of `chunk_bytes` bytes (0: 4096); a larger allocation gets a block of its own. A negative size is an error |
| `void arena_reset(Arena *arena)` | releases every allocation from the arena, keeping its memory for reuse |
| `void arena_destroy(Arena *arena)` | releases every allocation and the arena's memory; the arena cannot be used again |

After `arena_reset` or `arena_destroy`, reading or writing memory allocated
from the arena is an error. Passing a `NULL` or destroyed arena to these
functions or to `new` is an error, so destroying an arena twice is one too. An
arena that is never destroyed is collected like any other object.

## Predefined constants

Every program sees `M_PI` and `M_E`. Programs run by the `easyc` tool also
see the `bool` constants `HOST_LINUX`, `HOST_MACOS`, `HOST_WINDOWS` and
`HOST_WASM`, of which exactly one is `true`, and the tool accepts
`-D NAME[=VALUE]` to declare more (see the [README](../README.md#building)).
An application that embeds EasyC declares the constants it wants with
`ec_declare`; the `HOST_` constants are not predefined there.
