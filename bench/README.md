# Benchmarks

Seven small programs, each aimed at one part of the interpreter:

| Benchmark | Measures |
| --- | --- |
| `fib` | calls and returns (recursive Fibonacci of 32) |
| `loops` | integer arithmetic, comparisons and branches in nested loops |
| `sieve` | indexing a dynamic array (sieve of Eratosthenes, 10 rounds) |
| `nbody` | floating point and struct fields in a slice (5 bodies, 200,000 steps) |
| `sort` | function-pointer calls and swaps (quicksort of 300,000 ints) |
| `strings` | string concatenation, comparison, `StringBuilder` and the collector |
| `maps` | maps with integer keys (insert, look up, update, remove, iterate) and string keys (counting words) |

```sh
cmake --preset linux-gcc-release && cmake --build --preset linux-gcc-release
python3 bench/run.py                         # best of 3 runs each
python3 bench/run.py --save before.json      # ... change something ...
python3 bench/run.py --compare before.json   # speedups and their geometric mean
```

`run.py` checks each program's output against its `// output:` lines, so a change that makes a benchmark faster by computing something else fails instead.

## Results

Measured on a 12th Gen Intel Core i7-1260P (WSL2, 2 cores), with GCC 13.3 at `-O3`. Times are wall clock, best of 5 runs, including process start-up (about 1 ms).

| Benchmark | Before | After | Speedup |
| --- | --- | --- | --- |
| fib | 0.287 s | 0.145 s | 1.98× |
| loops | 0.640 s | 0.302 s | 2.12× |
| nbody | 0.961 s | 0.550 s | 1.75× |
| sieve | 1.861 s | 0.818 s | 2.28× |
| sort | 0.580 s | 0.340 s | 1.71× |
| strings | 0.238 s | 0.221 s | 1.07× |
| **geomean** | | | **1.77×** |

`maps` was added later and is not in this table. "Before" is the interpreter as of the editor-support commit. The changes are below; the geometric means are cumulative.

1. **Inline fast paths** for `int`, `long` and `double` arithmetic and comparisons: 1.03×.
2. **Fewer instructions** (1.34×):
   - *Fused compare-and-branch:* `JCMP` and `JCMPI` replace a comparison followed by `JF`.
   - *Immediate operands:* `JCMPI`, `ADDI` and `SUBI` take a small integer constant directly, instead of loading it first.
   - *Loop rotation:* `while` and `for` loops test their condition at the bottom, so each iteration runs one jump instead of two.

   For example, the sieve's inner loop went from 8 instructions per iteration to 5.
3. **Threaded dispatch** under GCC and Clang: 1.77×. The hottest instructions jump straight to the next instruction's handler through a table of label addresses. Other compilers, such as MSVC, and the remaining instructions use the `switch`. Defining `EC_NO_THREADED_DISPATCH` turns it off; that build is tested too. Loads and stores of a single slot also skip `memmove`.

`strings` barely changed. Its time goes to allocation: each new string is registered with the collector's object set, which the collector needs for scanning frames conservatively. Making that cheaper is a separate piece of work.

## Arenas

`alloc/new.ec` and `alloc/arena.ec` build the same per-frame data (a 500-node
list and a 256-element scratch array, 4,000 frames), from the collector and
from an arena reset each frame:

```sh
python3 bench/run.py --runs 5 alloc/new alloc/arena
```

| Benchmark | Time |
| --- | --- |
| `alloc/new` | 0.363 s |
| `alloc/arena` | 0.175 s |

The arena is 2.1 times faster (see [`ARENAS.md`](../docs/ARENAS.md)). These
two are not in the default set, which `run.py` takes from `bench/*.ec`.

## Maps

`lookup/linear.ec` and `lookup/map.ec` look up 1,000 names, 200 times, among
500 items: once by linear search over an array of structs, as scripts had to
before maps, and once through a map from name to item:

```sh
python3 bench/run.py --runs 5 lookup/linear lookup/map
```

| Benchmark | Time |
| --- | --- |
| `lookup/linear` | 1.390 s |
| `lookup/map` | 0.014 s |

The map is about 100 times faster here; the gap grows with the number of
items. Like the arena pair, these two are not in the default set.

Adding maps cost the other benchmarks about 2.5% (geometric mean, measured
against the previous commit, best of 7 alternating runs), up to 7–10% on
`nbody`. They run no map code: their bytecode is unchanged. The cost is in
how GCC lays out the interpreter loop, which is sensitive to any code added
to it. Keeping the map instructions in a separate function and
zero-initializing maps outside the inlined `zinit` recovered most of an
initial 14–21%. See [`DEFERRED_FEATURES.md`](../docs/DEFERRED_FEATURES.md).

## Comparison with other languages

[`compare/`](compare) has the same programs in Lua, Wren and Janet. `compare/build.py` downloads pinned releases (checked against SHA-256 hashes) and compiles each interpreter with the same compiler and flags as EasyC's release build. `compare/run.py` runs all four and checks every output against the EasyC original:

```sh
cmake --preset linux-gcc-release && cmake --build --preset linux-gcc-release
python3 bench/compare/build.py            # Lua 5.4.9, Wren 0.4.0, Janet 1.43.1 into build/compare/
python3 bench/compare/run.py --runs 5
```

Measured as above (i7-1260P, WSL2, GCC 13.3 at `-O3 -DNDEBUG` for all four), best of 5 runs. The ratios are each language's time divided by EasyC's, so above 1 means slower than EasyC:

| Benchmark | EasyC | Lua | Wren | Janet | Lua / EasyC | Wren / EasyC | Janet / EasyC |
| --- | --- | --- | --- | --- | --- | --- | --- |
| fib | 0.154 s | 0.156 s | 0.315 s | 0.185 s | 1.01 | 2.04 | 1.20 |
| loops | 0.290 s | 0.151 s | 0.691 s | 0.313 s | 0.52 | 2.38 | 1.08 |
| nbody | 0.618 s | 0.591 s | 1.608 s | 1.023 s | 0.96 | 2.60 | 1.65 |
| sieve | 0.833 s | 0.830 s | 1.926 s | 0.870 s | 1.00 | 2.31 | 1.04 |
| sort | 0.349 s | 0.373 s | 0.719 s | 0.372 s | 1.07 | 2.06 | 1.07 |
| strings | 0.226 s | 0.303 s | 0.495 s | 0.384 s | 1.34 | 2.20 | 1.70 |
| **geomean** | | | | | **0.95** | **2.26** | **1.26** |

`maps` was added after this table was measured, and is left out of its
geometric means. Measured the same way:

| Benchmark | EasyC | Lua | Wren | Janet | Lua / EasyC | Wren / EasyC | Janet / EasyC |
| --- | --- | --- | --- | --- | --- | --- | --- |
| maps | 0.393 s | 0.186 s | 0.656 s | 0.342 s | 0.47 | 1.67 | 0.87 |

Lua is about twice as fast on maps, by design more than by accident. EasyC
hashes keys with SipHash under a secret seed, so that a script cannot choose
keys that collide (see [`EMBEDDING.md`](../docs/EMBEDDING.md#isolation-and-capabilities)).
Lua hashes an integer key almost unchanged, so keys read in order (as here)
are also neighbours in memory; a seeded hash scatters them, and each lookup
in a large map misses the cache. String keys cost less than they did: a
string caches its hash after its first use as a key. The Janet ratio moved
between 0.87 and 1.05 over repeated runs.

On these programs, EasyC is about as fast as Lua (Lua is 5–8% faster overall), and faster than Janet and Wren. Repeating the whole run moves single benchmarks by up to 10% (`sieve` measured 1.00 for Lua once and 1.10 the next time), while the geometric means stay within 3%. Read differences of less than 10% on one benchmark as a tie. EasyC does more work per operation than the others: its integer arithmetic is checked for overflow and its arrays for bounds, where Lua wraps integers silently and Wren and Janet compute with doubles.

The clearest gap is `loops`, where Lua takes half EasyC's time. The inner loop is integer arithmetic on a `long` accumulator, which in EasyC is checked for overflow at every step. That loop is the place to look next.

How to read these numbers:

- They come from seven small programs on one machine. They say nothing about start-up cost, memory use, or calls between C and the script, which matter as much for an embedded language; the next section measures the last two.
- Each port is written the way that language is usually written, rather than translated line by line: Lua and Janet use tables for the n-body records, and Wren a class with accessors. Lua's arrays start at 1, so its ports shift their indexes. Wren and Janet numbers are doubles, so `sort` splits the 32-bit multiply of its random number generator to stay exact. Wren 0.4.0 has no number formatting, so `nbody` formats with a small helper, and Wren and Lua have no string builder, so `strings` collects a list of parts.
- Wren's core has no stand-alone interpreter, so `compare/wren_run.c` is a minimal host that runs a file. Lua and Janet use their own interpreters.
- Wren is the one surprise. Its own published benchmarks show it close to Lua, and here it is about twice as slow, with the default build options (NaN tagging and computed gotos both on). That is unexplained, so treat Wren's numbers with more caution than the others.

## Embedding: host code and calls between C and scripts

[`compare/embed/`](compare/embed) has the same small application written against each library's C API. Each host registers two native functions (`log_line` and `host_add`), loads a script, calls its `score` function once successfully and once so that it fails, and reports the error. Then it times a million calls from C into a script function (`inc`) and a million calls from the script into a native function (a script loop calling `host_add`). `build.py` builds the hosts with the interpreters, and `run.py` checks every host's output:

```sh
python3 bench/compare/build.py
python3 bench/compare/embed/run.py --runs 5 --list-api
```

Same machine and compiler flags as above, best of 5 runs:

| Host | Lines | API functions | Setup | C → script call | Script → C call |
| --- | --- | --- | --- | --- | --- |
| EasyC | 72 | 14 | 163 µs | 47.1 ns | 36.0 ns |
| Lua 5.4.9 | 64 | 14 | 145 µs | 36.3 ns | 29.3 ns |
| Wren 0.4.0 | 90 | 15 | 664 µs | 31.6 ns | 40.9 ns |
| Janet 1.43.1 | 80 | 21 | 1880 µs | 30.6 ns | 20.2 ns |

*Lines* counts the host's non-blank, non-comment lines, without the helpers all hosts share (`common.h`: a file reader and a timer). *API functions* counts the distinct library functions and macros the host uses. *Setup* is creating the interpreter, registering the natives and loading the script; the Lua host also opens Lua's standard libraries, as most hosts do.

**Integration effort is similar.** The EasyC and Lua hosts are about the same size; the Wren and Janet hosts are longer. What differs is what a host has to know:

- **EasyC:** natives are declared with an EasyC prototype (`"int host_add(int a, int b)"`), so the checker rejects scripts that call them wrongly before anything runs, and argument types are checked on calls from C. A host reads the script file itself, or configures a `read_file` callback.
- **Lua:** the shortest path to a working host, and `luaL_dofile` loads files. Natives check their own argument types (`luaL_checkinteger`), at run time.
- **Wren:** natives must be `foreign` methods of a class, bound by a callback that matches class names and signature strings; script functions are called through handles to the class and to each method signature; and errors arrive only through a callback, so the host keeps the last message itself.
- **Janet:** the host must protect values it keeps between calls from the garbage collector itself (`janet_gcroot` for the environment and for the fiber it reuses); forgetting that is a use-after-free that does not show up in a short test. Natives check their own arity and types.

**Calls from scripts into C now cost about the same as elsewhere.** Writing this comparison found two avoidable costs in EasyC, both fixed. Every native call formatted the name of its result type for an error message that is only needed when the native returns a wrong value. And every `ec_call` heap-allocated two small buffers for the arguments and result; small calls now use the stack. Before those fixes, the EasyC host measured 127.1 ns per call into the script and 68.4 ns per call into C.

**Calls from C into scripts are now about 1.3–1.5 times slower than in the others, down from 2.5–3 times.** The EasyC host looks each function up once with `ec_find_function` and calls it with `ec_call_function`, as the Wren and Janet hosts do with their handles (see [`FUNCTION_HANDLES.md`](../docs/FUNCTION_HANDLES.md)). Before, `ec_call` found the function by name, by comparing it with every function of the module, and parsed its signature string on every call: 93.5 ns per call here, and 806 ns in a module of 203 functions. `ec_call` now finds the function through a hash index and no longer parses signatures, so hosts that keep calling by name gain too (about 62 ns, whatever the module's size).
