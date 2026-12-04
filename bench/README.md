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

Not measured yet. The implementation plan asks for a comparison with Lua, Wren or Janet before EasyC claims any performance advantage. None of them is installed on the machine these numbers came from, so no such claim is made.
