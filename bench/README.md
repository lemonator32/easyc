# Benchmarks

Six small programs, each aimed at one part of the interpreter:

| Benchmark | Measures |
| --- | --- |
| `fib` | calls and returns (recursive Fibonacci of 32) |
| `loops` | integer arithmetic, comparisons and branches in nested loops |
| `sieve` | indexing a dynamic array (sieve of Eratosthenes, 10 rounds) |
| `nbody` | floating point and struct fields in a slice (5 bodies, 200,000 steps) |
| `sort` | function-pointer calls and swaps (quicksort of 300,000 ints) |
| `strings` | string concatenation, comparison, `StringBuilder` and the collector |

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

"Before" is the interpreter as of the editor-support commit. The changes are below; the geometric means are cumulative.

1. **Inline fast paths** for `int`, `long` and `double` arithmetic and comparisons: 1.03×.
2. **Fewer instructions** (1.34×):
   - *Fused compare-and-branch:* `JCMP` and `JCMPI` replace a comparison followed by `JF`.
   - *Immediate operands:* `JCMPI`, `ADDI` and `SUBI` take a small integer constant directly, instead of loading it first.
   - *Loop rotation:* `while` and `for` loops test their condition at the bottom, so each iteration runs one jump instead of two.

   For example, the sieve's inner loop went from 8 instructions per iteration to 5.
3. **Threaded dispatch** under GCC and Clang: 1.77×. The hottest instructions jump straight to the next instruction's handler through a table of label addresses. Other compilers, such as MSVC, and the remaining instructions use the `switch`. Defining `EC_NO_THREADED_DISPATCH` turns it off; that build is tested too. Loads and stores of a single slot also skip `memmove`.

`strings` barely changed. Its time goes to allocation: each new string is registered with the collector's object set, which the collector needs for scanning frames conservatively. Making that cheaper is a separate piece of work.

## Comparison with other languages

[`compare/`](compare) has the same six programs in Lua, Wren and Janet. `compare/build.py` downloads pinned releases (checked against SHA-256 hashes) and compiles each interpreter with the same compiler and flags as EasyC's release build. `compare/run.py` runs all four and checks every output against the EasyC original:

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

On these programs, EasyC is about as fast as Lua (Lua is 5–8% faster overall), and faster than Janet and Wren. Repeating the whole run moves single benchmarks by up to 10% (`sieve` measured 1.00 for Lua once and 1.10 the next time), while the geometric means stay within 3%. Read differences of less than 10% on one benchmark as a tie. EasyC does more work per operation than the others: its integer arithmetic is checked for overflow and its arrays for bounds, where Lua wraps integers silently and Wren and Janet compute with doubles.

The clearest gap is `loops`, where Lua takes half EasyC's time. The inner loop is integer arithmetic on a `long` accumulator, which in EasyC is checked for overflow at every step. That loop is the place to look next.

How to read these numbers:

- They come from six small programs on one machine. They say nothing about start-up cost, memory use, or calls between C and the script, which matter as much for an embedded language.
- Each port is written the way that language is usually written, rather than translated line by line: Lua and Janet use tables for the n-body records, and Wren a class with accessors. Lua's arrays start at 1, so its ports shift their indexes. Wren and Janet numbers are doubles, so `sort` splits the 32-bit multiply of its random number generator to stay exact. Wren 0.4.0 has no number formatting, so `nbody` formats with a small helper, and Wren and Lua have no string builder, so `strings` collects a list of parts.
- Wren's core has no stand-alone interpreter, so `compare/wren_run.c` is a minimal host that runs a file. Lua and Janet use their own interpreters.
- Wren is the one surprise. Its own published benchmarks show it close to Lua, and here it is about twice as slow, with the default build options (NaN tagging and computed gotos both on). That is unexplained, so treat Wren's numbers with more caution than the others.
