# EasyC

**C-inspired programming, without the headaches.**

![Photo of Easy-E holding The C Programming Language book](https://github.com/user-attachments/assets/175e5f39-f78e-492d-b1e0-013e85893023)

**EasyC** is a small, statically typed, interpreted programming language inspired by C. It uses traditional C-style syntax and keeps C's straightforward feel, but chooses safer behavior where that helps: garbage collection by default, checked pointers and arrays, explicit conversions, and useful errors instead of undefined behavior. EasyC is not source-compatible with C and does not keep C's programming model. C-like syntax does not mean C-like behavior.

EasyC is aimed first at **scripting and extending native applications**: a statically typed, C-inspired language that C developers can embed without learning a radically different syntax such as Lua's. It is also meant for education and tinkering. The runtime and C API are designed together as first-class parts of the project; resource limits and host-provided functionality are part of that direction. EasyC is not meant to replace C, Go, or Rust.

> **Project status:** EasyC is in early development. Milestones 0–5 are complete. The interpreter type-checks and runs programs with functions, primitive types, structs, enums, strings, fixed and dynamic arrays, slices, maps, checked pointers, function pointers, `new`, arenas, binary data (`Bytes`, `to_bytes`, `from_bytes`), `defer`, `try`/`catch`/`throw`, `goto`, and a basic standard library (math, strings, `StringBuilder`, parsing), with garbage collection and compile-time and runtime errors with source positions. Applications can embed the interpreter through the C API: register native functions, plain-data structs, handle and resource types, and constants; load scripts from strings or files; call exported script functions and receive callbacks; keep script values alive with references; exchange values; bound memory and instructions (with resumable yielding); and receive errors (see [`docs/EMBEDDING.md`](docs/EMBEDDING.md) and the [example applications](examples/README.md): a scripted robot, a scheduler for untrusted scripts, and a warehouse with hot-reloaded rules and an in-app console). Programs can span several files with `import` and `export` (each file loads once per state, circular imports are allowed, and imports are found next to the importing file or through search paths, `easyc -I DIR`). `easyc repl` evaluates declarations, statements and expressions interactively, showing each expression's value and type, and the same sessions are available to embedding hosts. `easyc disasm` shows the compiled bytecode, and `easyc debug` runs a program under a gdb-style debugger. The [language guide](docs/GUIDE.md) and [standard library reference](docs/STDLIB.md) document the language for its users. Builds install with a CMake package (`find_package(easyc)`) and pkg-config files, and the Emscripten build produces an npm package with a JavaScript API for browsers and Node (see [`wasm/README.md`](wasm/README.md)) and a browser playground. A VS Code extension highlights EasyC and shows `easyc check` problems as you type. The specification is a draft. [`bench/README.md`](bench/README.md) compares performance and host code with Lua, Wren and Janet; other claims about usability and advantages over those languages remain unvalidated.

## What is kept from C, and what is different

**Familiar from C:** declarations (`int f(int a)`, `Player *p`), expressions and operators, control flow, structs and enums, explicit types, function pointers, and a C embedding API.

**Different from C:**

- Garbage collection by default, with `defer` for explicit resource cleanup and optional arena allocation. GC-managed objects cannot be freed manually.
- Pointers are checked: dereferencing `NULL` is a runtime error, and there is no pointer arithmetic. Arrays and slices are bounds-checked.
- No implicit narrowing conversions, silent integer overflow, or uninitialized variables.
- Immutable UTF-8 strings, slices, dynamic arrays, and insertion-ordered maps (`int ages[string]`).
- No header files or preprocessor; modules use `import` and `export`.
- Macros, generics, sum/tuple/intersection types, closures, and methods are deferred.

## Highlights

- Traditional C-style syntax with safer semantics
- Static types, with checked casts and runtime errors instead of undefined behavior
- Garbage collection with `defer`, explicit resources, and optional arenas
- Embedding-first design: a small runtime, a stable C API, native function and type registration, and resource limits
- The CLI is a thin wrapper over the same runtime that applications embed

## Example

The following syntax is from the draft language specification:

```c
struct Player {
    string name;
    int health;
    int max_health;
};

void damage_player(Player *player, int damage) {
    player->health -= damage;
    if (player->health < 0) {
        player->health = 0;
    }
}

int main() {
    Player player = { .name = "Alice", .health = 100, .max_health = 100 };
    damage_player(&player, 25);
    print("%s has %d health", player.name, player.health);
    return 0;
}
```

A host application embeds the same runtime through the C API:

```c
static ec_Status native_print_message(ec_State *S, void *ud) {
    printf("%s\n", ec_to_string(S, 0, NULL));   /* argument 0 */
    return EC_OK;
}

ec_State *S = ec_new(&cfg);                     /* cfg.read_file loads script files */
ec_register_native(S, "void print_message(string msg)", native_print_message, NULL);

ec_Module *m;
if (ec_load_file(S, "script.ec", &m) == EC_OK) {
    ec_push_int(S, 42);
    if (ec_call(S, m, "on_event", 1) == EC_ERR_RUNTIME)  /* export void on_event(int id) */
        fprintf(stderr, "%s\n", ec_last_error(S)->message);
}
ec_free(S);
```

See [`docs/EMBEDDING.md`](docs/EMBEDDING.md) for the full guide.

## Language specification

New to EasyC? Start with [`docs/GUIDE.md`](docs/GUIDE.md), a tour of the language by example, and keep [`docs/STDLIB.md`](docs/STDLIB.md), the standard library reference, at hand.

The complete draft specification is available in [`docs/EasyC Language Specification.md`](docs/EasyC%20Language%20Specification.md).

Topics covered include:

- Lexical structure and literals
- Built-in types and type declarations
- Lexical structure, built-in types, and declarators
- Pointers, arrays, slices, dynamic arrays, maps, strings, structs, and enums
- Memory management: garbage collection, `defer` and resources, and arenas
- Declarations, functions, function pointers, and `typedef`
- Expressions and checked casts
- Statements, errors, and modules
- The embedding model
- Deferred features

## Implementation plan

The plan for the embeddable C library, the `easyc` CLI, and the REPL is in [`docs/IMPLEMENTATION_PLAN.md`](docs/IMPLEMENTATION_PLAN.md). It targets Windows, macOS, Linux, and WebAssembly.

## Design goals

- Make embedding in a native application a first-class use case, with a small runtime and a straightforward C API.
- Prefer familiar C syntax unless a change meaningfully improves safety or simplicity.
- Use safer defaults while allowing explicit control where it is useful.
- Prefer static checking and explicit conversions.
- Make invalid memory access, integer overflow, and failed conversions produce errors instead of undefined behavior.
- Provide a compact runtime with resource limits and clear host integration.
- Make EasyC approachable for education and tinkering.
- Keep the language small and independent from C source compatibility.

## Non-goals

- EasyC is not source-compatible with C, and is not a replacement for C or a general-purpose systems language.
- EasyC does not expose unchecked memory access or raw pointers to scripts.
- EasyC does not have a preprocessor, header files, inline assembly, classes, or a complex ownership system.
- EasyC does not currently have generics, macros, or namespaces; these are deferred.
- Checked operations alone are not a security sandbox for untrusted scripts.

## Building

You need CMake 3.21 or later, Ninja, and a C11 compiler. Pick the preset for your platform (`linux-gcc-release` for an optimized build):

```sh
cmake --preset linux-gcc          # or linux-clang, macos-universal, windows-msvc, ...
cmake --build --preset linux-gcc
ctest --preset linux-gcc
```

On Windows, run the `windows-msvc` and `windows-clang-cl` presets from a Visual Studio Developer prompt. The WebAssembly presets need extra tools: `wasm-emscripten` needs `EMSDK` to be set, and `wasm-wasi` needs `WASI_SDK_PATH` to be set and `wasmtime` on `PATH`. Build output goes to `build/<preset>/`.

To try the language interactively, run the REPL (`:help` lists its commands):

```text
$ build/linux-gcc/bin/easyc repl
> struct Point { int x; int y; };
> Point p = { .x = 1, .y = 2 };
> p
Point{ .x = 1, .y = 2 } : Point
> int sq(int v) {
...     return v * v;
... }
> sq(p.y + 10)
144 : int
```

`easyc debug file.ec [args...]` runs a program under a gdb-style debugger. It stops at the start of `main`, and its commands are:

- `step`, `next`, `finish`, `continue` to move through the program
- `break [FILE:]LINE` or `break FUNCTION`, `delete` and `info breakpoints`
- `bt`, `up`, `down` to look at the call stack
- `print NAME`, `locals` and `globals` to show variables
- `list` to show source, and `help` for the full list

It always stops at uncaught errors, with the stack still in place; `catch` makes it stop at caught errors too. Ctrl-C stops a running program at the next line.

```text
$ build/linux-gcc/bin/easyc debug tests/cli/debug.ec
main (debug.ec:11)
=> 11        int total = 0;
(edb) break add
Breakpoint 1 at debug.ec:5
(edb) continue
Breakpoint 1, add (debug.ec:5)
=> 5         int s = a + b;
(edb) locals
a = 0 : int
b = 0 : int
```

The command-line tool runs (`easyc file.ec`), checks (`easyc check`) and disassembles programs (`easyc disasm file.ec [function]` prints the bytecode, one instruction per line; `:disasm FUNC` does the same in the REPL). Its options (`easyc --help`):

| Option | Effect |
| --- | --- |
| `-I DIR` | also look for imported files in `DIR` (repeatable) |
| `-D NAME[=VALUE]` | declare the constant `NAME`: `true` without a value; otherwise an `int` (`long` if it needs more than 32 bits), `double`, `bool` (`true`/`false`) or `string`, judged by the form of `VALUE` (repeatable) |
| `--mem-limit=SIZE` | cap interpreter memory (`64M`; suffixes `K`, `M`, `G`) |
| `--max-instructions=N` | cap executed instructions |
| `--no-io` | no file access (imports fail) and `print` output discarded; errors still go to stderr |
| `--gc-stress` | collect garbage before every allocation (slow; for finding GC bugs) |
| `--color`, `--no-color` | force or disable colored diagnostics (default: only on a terminal) |
| `--json` | `check` only: write diagnostics to standard output as one line of JSON (for editors) |
| `-` as the file, `--name=PATH` | read the program from standard input; `PATH` names it in diagnostics, and imports are found next to it |

Programs also see `HOST_LINUX`, `HOST_MACOS`, `HOST_WINDOWS` and `HOST_WASM`, of which exactly one is `true`.

### Installing and linking

`cmake --install build/<preset> --prefix <dir>` installs `easyc.h`, the static and shared libraries, the `easyc` tool, a CMake package and pkg-config files. `cpack` in a build directory packs the same tree into an archive (`.tar.gz`, or `.zip` on Windows); the tree is relocatable. Configure with `-DCMAKE_BUILD_TYPE=Release` for release builds and `-DEC_BUILD_SHARED=OFF` to install only the static library.

```cmake
find_package(easyc 0.1 REQUIRED)
target_link_libraries(app PRIVATE easyc::easyc)   # or easyc::static / easyc::shared
```

```sh
cc app.c $(pkg-config --cflags --libs easyc)          # shared library
cc app.c $(pkg-config --cflags --libs easyc-static)   # static library
```

A project that includes EasyC with `add_subdirectory` or `FetchContent` gets the same `easyc::` targets. The `package/install-and-consume` test installs each build and compiles a separate program against it in all of these ways.

### WebAssembly and JavaScript

The `wasm-emscripten` preset also builds an npm package in `build/wasm-emscripten/npm`. It contains the interpreter as `easyc-core.wasm` and a JavaScript API (`easyc.mjs`, with TypeScript declarations) for browsers, web workers and Node 18 or later. `npm pack` in that directory makes the tarball. See [`wasm/README.md`](wasm/README.md):

```js
import { EasyC } from 'easyc';
const ec = await EasyC.create();
ec.load('main.ec', 'export int add(int a, int b) { return a + b; }').call('add', 40, 2);  // 42
```

The same build makes a playground: a static page in `build/wasm-emscripten/playground` with a syntax-highlighting editor, program output and a REPL. EasyC runs in a Web Worker, so long programs can be stopped without freezing the page. Serve the directory over HTTP (module workers do not load from `file://`):

```sh
python3 -m http.server -d build/wasm-emscripten/playground 8000   # then open http://localhost:8000
```

### Editor support

[`editors/vscode`](editors/vscode) is a Visual Studio Code extension. It provides highlighting, and shows problems from `easyc check` as you type. Its TextMate grammar (`syntaxes/easyc.tmLanguage.json`) also works in other editors that read TextMate grammars, and `easyc check --json` gives any editor machine-readable diagnostics.

### Benchmarks

[`bench/`](bench) has six benchmark programs and a runner. It checks each program's output and can compare against an earlier run:

```sh
cmake --preset linux-gcc-release && cmake --build --preset linux-gcc-release
python3 bench/run.py
```

[`bench/README.md`](bench/README.md) has the current numbers and the optimizations behind them. It also compares EasyC with Lua, Wren and Janet on the same programs: overall about as fast as Lua, and faster than Janet and Wren, on these six benchmarks.

CI (`.github/workflows/ci.yml`) builds every preset with warnings treated as errors and runs the test suite on each.

## Repository layout

```text
.
├── include/easyc.h     # public C API (the only installed header)
├── src/
│   ├── core/           # allocator, checked math, diagnostics
│   ├── api/            # implementation of easyc.h
│   └── host/           # optional desktop helpers: file loading, stdio
├── cli/                # the easyc command-line tool
├── bench/              # benchmark programs and runner
├── cmake/              # CMake package and pkg-config templates
├── editors/vscode/     # VS Code extension: grammar, diagnostics
├── examples/           # applications embedding EasyC: robot, scheduler, warehouse
├── wasm/               # npm package (C bindings, JavaScript API), playground/, tests
├── tests/
│   ├── unit/           # internal unit tests
│   ├── api/            # public API tests
│   ├── runner/         # golden-test runner
│   ├── package/        # builds a program against an installed EasyC
│   └── lang/           # golden .ec tests
├── .github/workflows/ # CI matrix: every preset, warnings as errors
├── docs/
│   ├── GUIDE.md        # a tour of the language
│   ├── STDLIB.md       # standard library reference
│   ├── EMBEDDING.md    # guide to the C API
│   ├── EasyC Language Specification.md
│   └── IMPLEMENTATION_PLAN.md
├── CMakeLists.txt
└── CMakePresets.json
```

## Contributing

Contributions are welcome. For now, the most useful contributions include:

- Reviewing and improving the draft language specification
- Proposing syntax or semantic changes
- Identifying ambiguities or unsafe edge cases
- Designing the parser, interpreter, runtime, or embedding API

Open an issue to discuss significant language or implementation changes before submitting a pull request.

## License

EasyC is available under the [MIT License](LICENSE).
