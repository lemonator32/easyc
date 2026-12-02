# EasyC Implementation Plan: Library, CLI, and REPL

*Draft · December 1, 2026*

This plan covers three deliverables, all written in C:

- an embeddable library (`libeasyc`) for Windows, macOS, Linux, and WebAssembly
- the `easyc` command-line tool
- an interactive REPL

It is based on the draft [EasyC Language Specification](EasyC%20Language%20Specification.md).

## 1. Ground rules

- **Language: C11**, kept to the subset MSVC supports. That means no VLAs and no `stdatomic.h` or `_Thread_local` requirement. GCC/Clang extensions such as computed-goto dispatch and `__builtin_*_overflow` are allowed only behind `#if`, with portable fallbacks.
- **No global mutable state.** All state lives in an `ec_State`, and you use one state per thread. Embedding hosts need this, and so does WASM.
- **The library core never touches the OS directly.** Allocation, file loading, output, clock, and interrupts all go through host callbacks in `ec_Config`. The filesystem loader and stdio output are separate optional source files that the CLI links in. The WASM and sandboxed builds leave them out.
- **No `setjmp`/`longjmp`, ever.** Errors unwind through per-function handler tables inside the VM, and the C API returns status codes. This keeps the WASM build simple, because WASM `setjmp` needs emulation, and it makes resumable execution possible.
- **Build with CMake ≥ 3.21 and `CMakePresets.json`.** Presets: `windows-msvc`, `windows-clang-cl`, `macos-universal` (arm64 + x86_64), `linux-gcc`, `linux-clang`, `wasm-emscripten`, `wasm-wasi`.

## 2. Repository layout

```text
include/easyc.h          # the only installed header (public, stable C ABI)
src/
  core/      alloc (limit-tracking), arena, utf8, strbuf, hash, diag, ckd (overflow-checked math), fmt (float<->string)
  front/     lexer, parser, ast, macro expansion (hygienic)
  sema/      module graph, name resolution, types, checker, narrowing, monomorphization, const-eval (`if const`)
  compile/   bytecode emitter, opcodes.h, slot allocator, disassembler
  vm/        interpreter loop, frames, unwind/handlers, gc, objects (string, slice buf, box, closure, list, map, any)
  std/       std core, string, StringBuilder, math, list<T>, map<K,V>, io (optional)
  api/       easyc.c: implements include/easyc.h
  host/      default fs loader + stdio sinks (desktop only)
cli/         main.c, cmd_run.c, cmd_check.c, repl.c, term_{win,posix}.c
wasm/        bindings.c, ts/ (npm wrapper), playground/
third_party/ isocline (REPL line editing), ryu (float formatting)
tests/       unit/, lang/ (golden .ec files), api/, fuzz/
```

## 3. Library architecture

The pipeline follows spec §1: **lex → parse → macro-expand → resolve → type-check and monomorphize → compile to bytecode → run on the VM.**

### 3.1 Key runtime decisions

Decide these first. They are hard to change later.

| Concern | Decision |
| --- | --- |
| VM shape | Register-based, Lua-style. Uses a non-recursive dispatch loop, so EasyC→EasyC calls don't grow the C stack. That gives guaranteed tail calls via `TAILCALL` (spec §7) and makes suspend/resume possible. |
| Value representation | Static types plus monomorphization mean every slot's type is known when compiling. Frames are arrays of 8-byte untagged slots, and opcodes are specialized by type (`ADD_I32`, `ADD_U8`, `ADD_F64`, …). Width/sign variants come from an operand byte so the opcode count stays small. |
| GC precision | Each function gets a **slot-kind bitmap** marking which slots hold GC references. The slot allocator never reuses a slot for both a ref and a non-ref. `any` takes 2 slots (type descriptor + payload). |
| Value-type structs and `T[N]` | Stored inline in consecutive slots, or inline in their containing object, with C-compatible layout for plain-data structs (spec §3.8). |
| `*T` pointers | Fat pointer `{object*, offset}`, so pointers to struct members and array elements stay traceable. Escape analysis boxes any local whose address is taken or that a closure captures (spec §3.5, §7). |
| Slices / strings | Slice = `{buf*, offset, len}`. Strings are immutable objects, and substrings share their parent buffer. |
| GC | Precise, stop-the-world mark-sweep in v1. The API should be designed so it can become incremental later (write-barrier hook in the object-store helpers from day one). |
| Errors | `throw` unwinds through a per-function handler table (try/catch/finally/defer ranges). It must interact correctly with `goto` (spec §6.2). Error traces are built from a pc→line table. |
| Overflow and conversions | All checked integer math goes through `core/ckd.h`, which uses builtins on GCC/Clang, intrinsics on MSVC, and a portable fallback otherwise. |
| Limits | The allocator counts live bytes against `memory_limit`. An instruction budget is decremented at calls and backward jumps, and the same check handles the interrupt flag. Over-budget behaviour is configurable: **error** or **yield** (resumable). |

### 3.2 Cross-platform determinism pitfalls

Handle these explicitly:

- **Float formatting and parsing:** `printf("%g")` output differs between MSVC and glibc, and `strtod` depends on the locale. Use Ryu for `convert!(string, double)` and a locale-independent parser for `std::parse_double`.
- **`map` iteration order** must not depend on platform pointer values. Hash by content, seed per state, and make the seed fixable for tests.
- **`size_t` is 32-bit on wasm32.** Never assume it can hold an `int64` or a slot.

### 3.3 Public API sketch (`include/easyc.h`)

```c
typedef struct ec_State ec_State;
typedef struct ec_Module ec_Module;
typedef enum { EC_OK, EC_ERR_LOAD, EC_ERR_RUNTIME, EC_ERR_MEMORY, EC_ERR_LIMIT,
               EC_YIELD, EC_INCOMPLETE /* REPL: needs more input */ } ec_Status;

typedef struct ec_Config {
    size_t      struct_size;          /* ABI forward-compat */
    ec_AllocFn  alloc;  void *alloc_ud;
    size_t      memory_limit;
    uint64_t    instruction_limit;    int limit_mode; /* error | yield */
    ec_LoaderFn loader; void *loader_ud;   /* NULL = no imports */
    ec_WriteFn  out, err; void *io_ud;
    const char *const *search_paths;
} ec_Config;

ec_State  *ec_new(const ec_Config *cfg);
void       ec_free(ec_State *S);
ec_Status  ec_define_const(ec_State *S, const char *name, ec_ConstValue v); /* for if const / defined! */
ec_Status  ec_register_native(ec_State *S, const char *qualified_name,
                              const char *signature /* "fn int(int, string)" */,
                              ec_NativeFn fn, void *ud);
ec_Status  ec_load(ec_State *S, const char *name, const char *src, size_t len, ec_Module **out);
ec_Status  ec_run_main(ec_State *S, ec_Module *m, int *exit_code);
/* Lua-style value stack for host calls: GC-safe, no dangling handles */
void ec_push_int(ec_State*, int64_t); void ec_push_string(ec_State*, const char*, size_t); /* ... */
ec_Status ec_call(ec_State *S, ec_Module *m, const char *export_name, int nargs, int nresults);
ec_Status ec_resume(ec_State *S);                 /* after EC_YIELD */
void      ec_interrupt(ec_State *S);              /* async-signal-safe flag */
const ec_Diagnostic *ec_diagnostics(ec_State *S, size_t *count);
/* Sessions (REPL support, also usable by hosts / playground) */
ec_Status ec_session_eval(ec_Session *s, const char *src, size_t len, ec_EvalResult *out);
```

- Native signatures are written in EasyC type syntax and parsed by the real type parser, so the checker statically knows the types of host functions.
- Opaque host handles are registered with `ec_register_type`. Plain-data structs can be shared with the host by layout, as spec §3.8 intends.
- Exported symbols use an `EC_API` macro: `__declspec(dllexport/dllimport)` on Windows, and `-fvisibility=hidden` plus `visibility("default")` elsewhere. Builds produce both shared and static libraries, with a versioned SONAME/compat version, a pkg-config file, and a CMake package config.

## 4. CLI (`easyc`)

```text
easyc <file.ec> [args...]           # same as `run`
easyc run   <file.ec> [args...]
easyc check <file.ec>               # load-time only: parse/expand/resolve/type-check, print diagnostics
easyc repl
easyc disasm <file.ec> [fn]         # dev aid
  -I <dir>  -D NAME[=value]  --mem-limit=64M  --max-instructions=N  --no-io  --gc-stress
```

- The CLI uses only the public API (dogfooding).
- It defines `HOST_WINDOWS`, `HOST_MACOS`, or `HOST_LINUX`, plus `HOST_WASM` under WASI.
- The process exit code is `main`'s return value. An uncaught `error` prints the message and trace to stderr and exits with 70.
- Ctrl-C uses `SetConsoleCtrlHandler` on Windows and `sigaction` on POSIX, and calls `ec_interrupt`.
- Diagnostics have the form `file:line:col: error: …` with a caret snippet, and are colored only when output is a TTY (on Windows, enable VT mode).

## 5. REPL

- **Line editing:** vendor **isocline** (MIT, C). It works natively on Windows consoles, macOS, and Linux, and supports history, multiline input, and completion hooks. linenoise has no Windows support, and replxx is C++. When stdin isn't a TTY, fall back to plain `fgets`.
- **Main problem:** the spec allows only declarations at top level and type-checks at load time. The fix is **layered session modules**:
  - Each input becomes a new synthetic module that implicitly `include!`s all previous layers. Later layers shadow earlier ones, so redefining `fn f` works.
  - Declarations (`fn`, `struct`, `define`, `using`, `require!`, …) are added to the layer as written.
  - A REPL-level `let x = …` becomes a layer global, so later inputs can see it.
  - Statements and expressions are wrapped in a synthetic `fn __repl_N()`, compiled, and run. An expression's value is printed as `value : type` using `typeof!` and `convert!(string, …)`, with a structural printer for structs, lists, and maps.
- **Multi-line input:** the parser returns `EC_INCOMPLETE` for unbalanced braces, an unterminated string, or a trailing operator, and the REPL shows a continuation prompt.
- **Meta-commands:** `:help :quit :type <expr> :load <file> :reset :disasm <fn> :limits :time <expr>`.
- **Where it lives:** the session engine goes in the library (`ec_session_*`) rather than in `cli/`, so the WASM playground and embedding hosts get the same REPL for free.

## 6. WebAssembly

| Target | Toolchain | Output | Use |
| --- | --- | --- | --- |
| Primary | Emscripten | `easyc.wasm` + ES-module glue, `-sMODULARIZE -sEXPORT_ES6 -sALLOW_MEMORY_GROWTH -sFILESYSTEM=0` | Browser and Node via an npm package (`easyc` / `@easyc/wasm`) |
| Secondary | wasi-sdk | `libeasyc.a` for wasm32-wasi, plus optionally the CLI as a WASI command | wasmtime and other runtimes, and server-side sandboxing |

- **TypeScript wrapper:** `EasyC.create({ memoryLimit, instructionLimit, loader: async path => src, stdout })`, then `.load()`, `.call()`, `.session()`. The loader, output, and native-function callbacks cross the boundary through a small `wasm/bindings.c` that uses `EM_JS` and function-table imports.
- **Browser responsiveness:** a long script blocks the main thread. Run it in a Web Worker, and/or use `limit_mode = yield` with an `ec_resume` loop that gives control back to the event loop. That only works if the VM never holds C stack frames across EasyC code. So `std::map`, sort comparators, and other natives that call closures must be **VM-aware natives** (they push a continuation frame instead of calling back recursively) or be written in EasyC.
- **Constraints:** no threads, no signals (interrupts go through `ec_interrupt` from JS), and 32-bit pointers.
- **Playground (later):** a static page with an editor, output, and REPL, built on `ec_session_*`.

## 7. Testing and CI

- **Golden language tests:** `tests/lang/**/*.ec` with inline expectations (`// expect: 42`, `// error: 3:9 cannot convert`, `// throws: overflow`). A C test-runner binary runs them under CTest, so there's no Python dependency. The same suite also runs against the WASM build under Node.
- **Unit tests** for lexer, checker, and GC internals, and **API tests**: a C host that exercises every `easyc.h` entry point, including limits, yield/resume, and native registration.
- **GC stress build** (`EC_GC_STRESS`): collect on every allocation. This is the most effective way to catch missing roots.
- **Sanitizers:** ASan and UBSan on Linux/macOS, ASan on MSVC. **Fuzzing:** libFuzzer on `ec_load` (parser, macros, checker) and on load-then-run with tight limits.
- **GitHub Actions matrix:** Windows (MSVC, clang-cl), macOS (universal), Ubuntu (gcc, clang, sanitizers), Emscripten (emsdk + Node), and wasi-sdk (wasmtime). Release jobs package the library (shared/static/headers), CLI binaries per OS, and the npm package.

## 8. Milestones

0. **Scaffolding:** CMake presets, CI matrix including Emscripten (green from the start, so portability breakage shows up immediately), the `easyc.h` skeleton, allocator with limits, diagnostics, test runner.
1. **Front end:** lexer, parser with source spans, AST dump, `easyc check`. Fuzz the parser.
2. **Vertical slice:** ints, floats, bool, string, `let`, functions, control flow, structs, checker, bytecode, VM, mark-sweep GC, `std::print`, `easyc run`. Instruction and memory limits are included here because they are hard to add later. A **minimal REPL** also starts here.
3. **Type system:** pointers with escape boxing, arrays and slices, nullables with narrowing, `??` and `?.`, enums, unions, `any`, `convert!`, `typeof!`, `is!`, switch exhaustiveness and termination rules.
4. **Control:** try/catch/finally/throw, `defer`, `goto`, labeled break/continue, error traces.
5. **Functions:** closures (capture by reference), methods and receivers, bound methods, tail calls, for-each and iterators.
6. **Compile time:** generics with monomorphization, `list<T>` and `map<K,V>`, hygienic macros, `if const` and `defined!`.
7. **Modules:** `export`, `include!`, `require!`, loader hook, search paths, cycles and initialization order.
8. **REPL complete:** session layering, meta-commands, completion.
9. **Embedding polish:** typed native registration, userdata, struct sharing, yield/resume, ABI freeze for v0.x, an embedding guide and examples.
10. **WASM packaging:** TS wrapper, npm publish, playground.
11. **Performance:** computed-goto dispatch, superinstructions, string interning, incremental GC.

## 9. Spec gaps to settle

Found while planning:

1. The spec doesn't define an **embedding API** yet. Section 3.3 above is a proposal and should become a spec section.
2. **Program arguments:** `fn int main()` takes no parameters, so how does the CLI pass `argv`? Suggestion: `std::args() -> string[]`.
3. **Uncaught errors in `main`:** the spec should define the exit code and where output goes.
4. **Output sink:** what `std::print` writes to (assumed: a host callback), and whether `std::io` exists in sandboxed mode.
5. **Possible typo in spec §3.6:** `let auto = int[]{1, 2, 3};` reads as a variable named `auto`. Probably intended: `let a = int[]{…};`.
6. **REPL semantics** (redefinition and shadowing) aren't covered by the "declarations only at top level" rule. Either document the layering approach or say that REPLs are outside the spec.
7. **Over-budget behaviour:** say whether exceeding the instruction limit always throws a catchable `error`, or whether it is uncatchable or resumable. Recommendation: make it uncatchable by EasyC code, so scripts can't swallow it with `catch`.
