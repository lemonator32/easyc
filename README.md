# EasyC

**EasyC** is a mostly statically typed, garbage-collected, interpreted programming language with C-style syntax. It is designed to feel familiar to C programmers while removing sharp edges such as manual memory management, pointer arithmetic, preprocessor behavior, and undefined behavior.

EasyC is intended for embedding in host applications in a style similar to Lua or Python, with a C-friendly API, memory limits, and instruction limits.

> **Project status:** EasyC is in early development. The lexer and parser are complete (milestone 1): `easyc check file.ec` reports syntax errors and `easyc check --dump-ast file.ec` prints the syntax tree. Type checking and running programs are not implemented yet.

## Highlights

- C-familiar syntax and control flow
- Static types by default, with `any` as an explicit dynamic escape hatch
- Managed pointers and bounds-checked slices
- Garbage collection with no manual memory management
- Fixed-size arrays, growable lists, maps, and immutable UTF-8 strings
- Generics, closures, methods, namespaces, modules, and hygienic macros
- Checked conversions and runtime errors instead of undefined behavior
- Configurable modules and host-provided constants

## Example

The following syntax is from the draft language specification:

```c
struct Point {
    float x;
    float y;
}

fn float Point::length(const self) {
    return std::sqrt(self.x * self.x + self.y * self.y);
}

fn int main() {
    let Point p = Point{ .x = 3.0, .y = 4.0 };
    std::print(convert!(string, p.length()));
    return 0;
}
```

## Language specification

The complete draft specification is available in [`docs/EasyC Language Specification.md`](docs/EasyC%20Language%20Specification.md).

Topics covered include:

- Lexical structure and literals
- Built-in types and type declarations
- Pointers, arrays, slices, strings, structs, unions, and enums
- Expressions and checked conversions
- Functions, closures, and methods
- Generics and macros
- Modules and namespaces
- Error handling

## Implementation plan

The plan for the embeddable C library, the `easyc` CLI, and the REPL is in [`docs/IMPLEMENTATION_PLAN.md`](docs/IMPLEMENTATION_PLAN.md). It targets Windows, macOS, Linux, and WebAssembly.

## Design goals

- Keep C-style syntax familiar while removing difficult and unsafe features.
- Prefer static checking and explicit conversions.
- Make invalid memory access, integer overflow, and failed conversions produce errors instead of undefined behavior.
- Provide a compact, embeddable design with resource limits.
- Keep the language independent from C source compatibility.

## Non-goals

- EasyC is not source-compatible with C.
- EasyC does not support manual memory management or pointer arithmetic.
- EasyC does not expose inline assembly or a C preprocessor.

## Building

You need CMake 3.21 or later, Ninja, and a C11 compiler. Pick the preset for your platform:

```sh
cmake --preset linux-gcc          # or linux-clang, macos-universal, windows-msvc, ...
cmake --build --preset linux-gcc
ctest --preset linux-gcc
```

On Windows, run the `windows-msvc` and `windows-clang-cl` presets from a Visual Studio Developer prompt. The WebAssembly presets need extra tools: `wasm-emscripten` needs `EMSDK` to be set, and `wasm-wasi` needs `WASI_SDK_PATH` to be set and `wasmtime` on `PATH`. Build output goes to `build/<preset>/`.

## Repository layout

```text
.
├── include/easyc.h     # public C API (the only installed header)
├── src/
│   ├── core/           # allocator, arena, UTF-8, checked math, diagnostics
│   ├── front/          # lexer, parser, syntax tree
│   ├── api/            # implementation of easyc.h
│   └── host/           # optional desktop helpers: file loading, stdio
├── cli/                # the easyc command-line tool
├── tests/
│   ├── unit/           # internal unit tests
│   ├── api/            # public API tests
│   ├── runner/         # golden-test runner
│   ├── lang/           # golden .ec tests
│   ├── cli/            # inputs for the CLI tests
│   └── fuzz/           # fuzz target and CI smoke driver
├── docs/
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
