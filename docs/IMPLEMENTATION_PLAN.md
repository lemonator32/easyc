# EasyC Implementation Plan: Library, CLI, and REPL

*Draft · December 2, 2026*

This plan covers three deliverables, all written in C:

- an embeddable library (`libeasyc`) for Windows, macOS, Linux, and WebAssembly
- the `easyc` command-line tool
- an interactive REPL

It is based on the draft [EasyC Language Specification](EasyC%20Language%20Specification.md) (v0.3).

## 1. Product direction

EasyC is a C-inspired scripting language for native applications, also suited to education and tinkering. Its practical differentiator is an embedding-first runtime: native application developers should be able to write scripts in a statically typed language whose syntax and programming style feel familiar to C developers. EasyC is not intended to replace C or compete as a general-purpose systems language.

The design decisions this plan follows:

- **Traditional C-style syntax** (`int f(int a)`, `Player *p`, `->`, casts), with safer semantics. Syntax is not changed merely to resemble C where the semantics are different.
- **Mixed memory management:** garbage collection by default, explicit resource cleanup with `defer`, and optional arena allocation. GC-managed objects can never be manually freed.
- **Embedding first:** the runtime and C API are designed together. The CLI is a thin host of the same runtime that applications embed.
- **A small language:** macros, generics, sum/tuple/intersection types, closures, methods, and unions are deferred, and `any` is dropped (spec §11). Maps were added once general scripting needs justified them ([`DEFERRED_FEATURES.md`](DEFERRED_FEATURES.md)). Do not implement a feature merely because an earlier draft described it.

## 2. Ground rules

- **Language: C11**, kept to the subset MSVC supports. That means no VLAs and no `stdatomic.h` or `_Thread_local` requirement. GCC/Clang extensions such as computed-goto dispatch and `__builtin_*_overflow` are allowed only behind `#if`, with portable fallbacks.
- **No global mutable state.** All state lives in an `ec_State`, and you use one state per thread. Embedding hosts need this, and so does WASM.
- **The library core never touches the OS directly.** Allocation, file loading, output, clock, and interrupts all go through host callbacks in `ec_Config`. The filesystem loader and stdio output are separate optional source files that the CLI links in. The WASM and sandboxed builds leave them out.
- **No `setjmp`/`longjmp`, ever.** Errors unwind through per-function handler tables inside the VM, and the C API returns status codes. This keeps the WASM build simple, because WASM `setjmp` needs emulation, and it makes resumable execution possible.
- **Build with CMake ≥ 3.21 and `CMakePresets.json`.** Presets: `windows-msvc`, `windows-clang-cl`, `macos-universal` (arm64 + x86_64), `linux-gcc`, `linux-clang`, `wasm-emscripten`, `wasm-wasi`.

## 3. Repository layout

```text
include/easyc.h          # the only installed header (public, stable C ABI)
src/
  core/      alloc (limit-tracking), arena, utf8, strbuf, hash, diag, ckd (overflow-checked math), fmt (float<->string)
  front/     lexer, parser, ast
  sema/      module graph, name resolution, types, checker, const-eval (array sizes, constants)
  compile/   bytecode emitter, opcodes.h, slot allocator, disassembler
  vm/        interpreter loop, frames, unwind/handlers, gc, objects (string, slice buf, box, dynamic array, arena, resource handle)
  std/       built-in functions (print, array_*, arena_*, to_string, parse_*), string, StringBuilder, math, io (optional)
  api/       easyc.c: implements include/easyc.h
  host/      default fs loader + stdio sinks (desktop only)
cli/         main.c, cmd_run.c, cmd_check.c, repl.c, term_{win,posix}.c
wasm/        bindings.c, ts/ (npm wrapper), playground/
third_party/ isocline (REPL line editing), ryu (float formatting)
tests/       unit/, lang/ (golden .ec files), api/, fuzz/
```

## 4. Library architecture

The pipeline follows spec §1: **lex → parse → resolve → type-check → compile to bytecode → run on the VM.** (Macro expansion is deferred with macros.)

### 4.1 Key runtime decisions

Decide these first. They are hard to change later.

| Concern | Decision |
| --- | --- |
| VM shape | Register-based, Lua-style. Uses a non-recursive dispatch loop, so EasyC→EasyC calls don't grow the C stack. That makes suspend/resume possible. |
| Value representation | Static types mean every slot's type is known when compiling (there are no generics to instantiate). Frames are arrays of 8-byte untagged slots, and opcodes are specialized by type (`ADD_I32`, `ADD_U8`, `ADD_F64`, …). Width/sign variants come from an operand byte so the opcode count stays small. |
| GC precision | Each function gets a **slot-kind bitmap** marking which slots hold GC references. The slot allocator never reuses a slot for both a ref and a non-ref. |
| Value-type structs and `T[N]` | Stored inline in consecutive slots, or inline in their containing object, with C-compatible layout for plain-data structs (spec §3.8). `typedef` aliases are erased by the checker. |
| Managed pointers | A pointer is a GC-traced reference to an object plus an offset to the element or member it designates (a variable, member, or array element). There is no arithmetic, so no extent tracking is needed: the checker only needs null checks, bounds checks on indexing, and liveness for arena memory. Locals whose address is taken or that are captured are promoted to heap boxes by the compiler. |
| Slices and dynamic arrays | Slice = `{buf*, offset, len}`. A dynamic array is a heap object holding a buffer and a length. A slice of a dynamic array is valid until the array grows. Strings are immutable objects, and substrings share their parent buffer. |
| Explicit lifetimes | Three categories (spec §4): GC objects (never freed manually), host resource handles (closed explicitly, optionally finalized), and arena allocations. Arena objects are checked on access (see below), and arena memory counts against `memory_limit`. |
| Arenas | An arena is a VM object owning a block list. Each arena object carries a generation, and pointers/slices into arena memory record it, so access after `arena_reset`/`arena_destroy` throws. Decide whether the collector traces arena contents (it must if arena memory can hold pointers to GC objects). |
| GC | **Non-moving, precise, stop-the-world mark-sweep** in v1, so native code can hold stable addresses. The API should be designed so it can become incremental later (write-barrier hook in the object-store helpers from day one). |
| Rooting for hosts | Values on the API value stack are roots. Longer-lived host references use explicit `ec_Ref` handles that the host releases. Native code must not retain a managed pointer any other way. |
| Errors | `throw` unwinds through a per-function handler table (try/catch and block-scoped `defer` ranges). It must interact correctly with `goto` (spec §7.2). Error traces are built from a pc→line table. |
| Overflow and casts | All checked integer math goes through `core/ckd.h`, which uses builtins on GCC/Clang, intrinsics on MSVC, and a portable fallback otherwise. |
| Limits | The allocator counts live bytes against `memory_limit`. An instruction budget is decremented at calls and backward jumps, and the same check handles the interrupt flag. Over-budget behaviour is configurable: **error** or **yield** (resumable), and is never catchable by script `catch`. |

### 4.2 Cross-platform determinism pitfalls

Handle these explicitly:

- **Float formatting and parsing:** `printf("%g")` output differs between MSVC and glibc, and `strtod` depends on the locale. Use Ryu for `to_string(double)` and a locale-independent parser for `parse_double`.
- **`size_t` is 32-bit on wasm32.** Never assume it can hold an `int64` or a slot.

### 4.3 Public API sketch (`include/easyc.h`)

```c
typedef struct ec_State ec_State;
typedef struct ec_Module ec_Module;
typedef struct ec_Ref ec_Ref;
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
ec_Status  ec_define_const(ec_State *S, const char *name, ec_ConstValue v); /* host-provided global const */
ec_Status  ec_register_native(ec_State *S, const char *prototype /* "void set_health(Player *p, int health)" */,
                              ec_NativeFn func, void *ud);
ec_Status  ec_register_type(ec_State *S, const ec_TypeDesc *desc); /* plain-data struct (by layout), opaque handle, or resource with close/finalize */
ec_Status  ec_load(ec_State *S, const char *name, const char *src, size_t len, ec_Module **out);
ec_Status  ec_load_file(ec_State *S, const char *path, ec_Module **out); /* via the configured loader */
ec_Status  ec_run_main(ec_State *S, ec_Module *m, int *exit_code);
/* Lua-style value stack for host calls: values on it are GC roots */
void ec_push_int(ec_State*, int64_t); void ec_push_string(ec_State*, const char*, size_t); /* ... */
ec_Ref   *ec_ref_new(ec_State*, int stack_index);  void ec_ref_release(ec_State*, ec_Ref*);
ec_Status ec_call(ec_State *S, ec_Module *m, const char *export_name, int nargs, int nresults);
ec_Status ec_resume(ec_State *S);                 /* after EC_YIELD */
void      ec_interrupt(ec_State *S);              /* async-signal-safe flag */
const ec_Diagnostic *ec_diagnostics(ec_State *S, size_t *count);
/* Sessions (REPL support, also usable by hosts / playground) */
ec_Status ec_session_eval(ec_Session *s, const char *src, size_t len, ec_EvalResult *out);
```

- Native prototypes are written in EasyC's C-style declaration syntax and parsed by the real parser, so the checker statically knows the types of host functions.
- Host types are registered with `ec_register_type`. Plain-data structs can be shared with the host by layout, as spec §3.8 intends. Resource types carry a close function and an optional finalizer (spec §4.3).
- Exported symbols use an `EC_API` macro: `__declspec(dllexport/dllimport)` on Windows, and `-fvisibility=hidden` plus `visibility("default")` elsewhere. Builds produce both shared and static libraries, with a versioned SONAME/compat version, a pkg-config file, and a CMake package config.
- The CLI is a client of this API only (see §5).

## 5. CLI (`easyc`)

```text
easyc <file.ec> [args...]           # same as `run`
easyc run   <file.ec> [args...]
easyc check <file.ec>               # load-time only: parse/resolve/type-check, print diagnostics
easyc repl
easyc disasm <file.ec> [func]         # dev aid
  -I <dir>  -D NAME[=value]  --mem-limit=64M  --max-instructions=N  --no-io  --gc-stress
```

- The CLI uses only the public API (dogfooding).
- It defines the host constants `HOST_WINDOWS`, `HOST_MACOS`, or `HOST_LINUX`, plus `HOST_WASM` under WASI, with `ec_define_const`. Scripts read them as ordinary `const` values.
- `main` may be `int main()` or `int main(string args[])`; the CLI passes the program arguments to the latter. The process exit code is `main`'s return value. An uncaught `error` prints the message and trace to stderr and exits with 70.
- Ctrl-C uses `SetConsoleCtrlHandler` on Windows and `sigaction` on POSIX, and calls `ec_interrupt`.
- Diagnostics have the form `file:line:col: error: …` with a caret snippet, and are colored only when output is a TTY (on Windows, enable VT mode).

## 6. REPL

- **Line editing:** vendor **isocline** (MIT, C). It works natively on Windows consoles, macOS, and Linux, and supports history, multiline input, and completion hooks. linenoise has no Windows support, and replxx is C++. When stdin isn't a TTY, fall back to plain `fgets`.
- **Main problem:** the spec allows only declarations at top level and type-checks at load time. The fix is **layered session modules**:
  - Each input becomes a new synthetic module that implicitly `import`s all previous layers. Later layers shadow earlier ones, so redefining a function works.
  - Declarations (functions, `struct`, `enum`, `typedef`, …) are added to the layer as written.
  - A REPL-level variable declaration becomes a layer global, so later inputs can see it.
  - Statements and expressions are wrapped in a synthetic function `__repl_N()`, compiled, and run. An expression's value is printed as `value : type`, using `to_string` for scalars and a structural printer for structs and arrays.
- **Multi-line input:** the parser returns `EC_INCOMPLETE` for unbalanced braces, an unterminated string, or a trailing operator, and the REPL shows a continuation prompt.
- **Meta-commands:** `:help :quit :type <expr> :load <file> :reset :disasm <func> :limits :time <expr>`.
- **Where it lives:** the session engine goes in the library (`ec_session_*`) rather than in `cli/`, so the WASM playground and embedding hosts get the same REPL for free.

## 7. WebAssembly

| Target | Toolchain | Output | Use |
| --- | --- | --- | --- |
| Primary | Emscripten | `easyc.wasm` + ES-module glue, `-sMODULARIZE -sEXPORT_ES6 -sALLOW_MEMORY_GROWTH -sFILESYSTEM=0` | Browser and Node via an npm package (`easyc` / `@easyc/wasm`) |
| Secondary | wasi-sdk | `libeasyc.a` for wasm32-wasi, plus optionally the CLI as a WASI command | wasmtime and other runtimes, and server-side sandboxing |

- **TypeScript wrapper:** `EasyC.create({ memoryLimit, instructionLimit, loader: async path => src, stdout })`, then `.load()`, `.call()`, `.session()`. The loader, output, and native-function callbacks cross the boundary through a small `wasm/bindings.c` that uses `EM_JS` and function-table imports.
- **Browser responsiveness:** a long script blocks the main thread. Run it in a Web Worker, and/or use `limit_mode = yield` with an `ec_resume` loop that gives control back to the event loop. That only works if the VM never holds C stack frames across EasyC code. So any native that calls back into a script function pointer (a sort comparator, for example) must be a **VM-aware native** (it pushes a continuation frame instead of calling back recursively) or be written in EasyC.
- **Constraints:** no threads, no signals (interrupts go through `ec_interrupt` from JS), and 32-bit pointers.
- **Playground (later):** a static page with an editor, output, and REPL, built on `ec_session_*`.

## 8. Testing and CI

- **Golden language tests:** `tests/lang/**/*.ec` with inline expectations (`// expect: 42`, `// error: 3:9 cannot convert`, `// throws: overflow`). A C test-runner binary runs them under CTest, so there's no Python dependency. The same suite also runs against the WASM build under Node.
- **Unit tests** for lexer, checker, and GC internals, and **API tests**: a C host that exercises every `easyc.h` entry point, including limits, yield/resume, native registration, and reference rooting.
- **Safety tests:** `NULL` dereference, out-of-range index, checked overflow and casts, use after `close`, and use after `arena_reset`/`arena_destroy` must all throw an `error` and never crash.
- **GC stress build** (`EC_GC_STRESS`): collect on every allocation. This is the most effective way to catch missing roots, including roots held by native code.
- **Sanitizers:** ASan and UBSan on Linux/macOS, ASan on MSVC. **Fuzzing:** libFuzzer on `ec_load` (parser, checker) and on load-then-run with tight limits.
- **GitHub Actions matrix:** Windows (MSVC, clang-cl), macOS (universal), Ubuntu (gcc, clang, sanitizers), Emscripten (emsdk + Node), and wasi-sdk (wasmtime). Release jobs package the library (shared/static/headers), CLI binaries per OS, and the npm package.

## 9. Milestones

*Status (December 2026):* milestones 0–5 are complete, including arenas. Of the questions in §10, 1, 2, 3, 5, 6, 7, 8, 9, 10 and 11 are settled, and 4 remains open. Maps were added after the milestones ([`DEFERRED_FEATURES.md`](DEFERRED_FEATURES.md)).

0. **Scaffolding:** CMake presets, CI matrix, public `easyc.h` skeleton, allocator with limits, diagnostics, and test runner.
1. **Usable language** (highest priority): traditional C-style syntax, functions and variables, primitive types, structs and enums, expressions and control flow, static type checking, strings and arrays, and helpful compiler errors. Keep the first release small enough for education and tinkering, and run it from the CLI.
2. **Safe runtime:** garbage collection, checked pointers, bounds-checked arrays and slices, `NULL` checks, checked arithmetic, `defer` and explicit resource cleanup, `new`, and a basic standard library. Arenas can follow once the collector is stable.
3. **Embedding MVP:** VM create/destroy, source-string and file execution, native function registration, value exchange between C and EasyC, runtime errors, and multiple independent states through the public C API. Build a tiny native host that exposes a function or struct and runs an EasyC script; use this as the flagship demonstration and API usability check.
4. **Advanced embedding:** custom allocators, native type and resource registration, script callbacks, resource limits, GC integration with native references (rooting), and sandbox capability design. Treat limits as one part of isolation, not a complete sandbox by themselves.
5. **Developer experience:** CLI and REPL polish, documentation, module and packaging story, debugger, editor support, performance work, and example embedded applications. Add WASM packaging when the host/runtime boundary is established.

## 10. Spec gaps and validation to settle

Decisions taken in spec v0.3 (traditional syntax, mixed memory management, no pointer arithmetic, deferred macros and advanced types, `main` arguments, uncatchable limit errors) are no longer open. What remains:

1. **Embedding API spec section.** Spec §10 describes the workflow and capabilities. The concrete API in §4.3 above is a proposal that still needs to become a precise spec section and be tested against the example host. *Settled:* spec §10 states what the API guarantees (states, host declarations, value exchange, references, errors, limits, isolation) and refers to `include/easyc.h` and `docs/EMBEDDING.md` for the exact functions. Its example compiles against the library.
2. **Output sink:** what `print` writes to (assumed: a host callback), and whether I/O functions exist in sandboxed mode. *Settled:* `print` writes to the host's `cfg.out` callback and uncaught error traces to `cfg.err` (either may be NULL to discard). The core library never touches the file system: `ec_load_file` and `import` read files only through the host's `cfg.read_file`. The standard library has no other I/O, so sandboxed mode needs no separate rule.
3. **REPL semantics** (redefinition and shadowing) aren't covered by the "declarations only at top level" rule. *Settled:* the layering approach of §6, documented for hosts in `docs/EMBEDDING.md` (REPL sessions). A later declaration hides an earlier one for later inputs, while code compiled earlier keeps the declaration it saw; declarations inside a statement input are local to it.
4. **Syntax spellings that depart from C** (spec §1.3): `T name[..]` for dynamic arrays, `new` / `new(arena)`, `import` / `export`, `a[i:j]` slicing, `for (T x : e)`, and the restricted declarator subset (no arrays of arrays or pointers to arrays). Review each for C-developer familiarity; do not change syntax solely for superficial resemblance.
5. **Struct/enum conventions:** global enum members and the `struct` name used as a type without the keyword differ from classic C. Confirm both. *Settled:* both are implemented as proposed and documented in `docs/GUIDE.md` (Structs, enums and pointers).
6. **Arena design:** how the collector treats arena contents, whether arena pointers can be stored in GC objects, and the generation-check cost (§4.1). *Settled and implemented:* [`ARENAS.md`](ARENAS.md) puts arena memory in ordinary `ec_Dyn` chunks that the collector traces, so arena pointers can go anywhere, and invalidates them by setting their length to 0, so the existing length checks catch stale access at no extra cost.
7. **Host reference API:** the exact shape of `ec_Ref`, the value stack, and finalizers for resource types, with a documented rule for what native code may hold across collections. *Settled:* `ec_ref_new`, `ec_push_ref` and `ec_ref_release` in `include/easyc.h`, and optional resource finalizers in `ec_TypeDesc` (they may not call the API). `docs/EMBEDDING.md` (Garbage collection and references) gives the rule: a value is safe while it is on the value stack or behind a reference, and native code may keep no other pointer to it. Function handles need no reference, and `cfg.gc_stress` exposes natives that break the rule.
8. **Serialization without pointer reinterpretation.** There is no `void *` or `byte *` aliasing. Decide whether a checked conversion of a plain-data struct to a `byte[]` view is wanted. *Settled and implemented:* [`SERIALIZATION.md`](SERIALIZATION.md): no view, which the VM's 8-byte slots make impossible anyway. `to_bytes` and `from_bytes` copy plain-data values to and from their little-endian C layout, in a new immutable `Bytes` type that shares the string representation (`byte[]` takes 8 bytes per byte) and crosses the C API as its own value type.
9. **Deferred features that hosts may need sooner:** `any` or sum types for generic host values, a map type, closures for callbacks, and unions. Revisit once the embedded example shows whether typed handles and function pointers are enough. *Settled:* [`DEFERRED_FEATURES.md`](DEFERRED_FEATURES.md). Maps (`V name[K]`) are implemented: insertion-ordered, a missing key throws, keys hashed with seeded SipHash-1-3 (`ec_Config.hash_seed`), no addresses of entries, and they do not cross the C API. Closures and unions stay deferred (callbacks take an id and look their data up in a map; sum types may return as one checked, tagged `union`), and `any` is dropped.
10. **Validate the embedding proposition.** Build a small C application that registers a native function or type, loads a script, calls a script function, and reports an error. Use the experience to refine the API and compare integration effort and performance with Lua, Wren, or Janet before claiming an advantage. *Done:* the example applications exist (`examples/`), and `bench/README.md` compares interpreter performance on six benchmarks, host code for the same task, and the cost of calls between C and scripts with all three. The comparison led to two fixes in the native-call and `ec_call` paths, and to function handles ([`FUNCTION_HANDLES.md`](FUNCTION_HANDLES.md)): `ec_call` finds a function through a per-module name index, and hosts can look a function up once with `ec_find_function` and call it with `ec_call_function`. That halved the cost of a call from C into a script (93.5 to 47 ns). Lua, Wren and Janet still take 31–36 ns.
11. **Spec §8 and the built-in `error` struct** should be checked against the REPL and the C API, so host-visible errors carry the same message, code, and trace as script-visible ones. *Settled:* a caught error, an uncaught error reported to the host (`ec_last_error`) and an error in a REPL session carry the same message, code (-1 for runtime errors) and trace; `tests/api/test_api.c` checks the host and REPL sides. REPL traces name an input `<input>` rather than its internal function.
