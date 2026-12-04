# easyc (WebAssembly)

EasyC is a statically typed scripting language with C-style syntax, built to be embedded. This package is the EasyC interpreter compiled to WebAssembly, with a JavaScript API for browsers, web workers and Node 18 or later. It is the same runtime as the C library, so scripts behave the same in both.

```js
import { EasyC } from 'easyc';

const ec = await EasyC.create({ stdout: (text) => output.append(text) });

ec.registerNative('double now_ms()', () => performance.now());

const m = ec.load('game.ec', `
    export int score(int hits, double seconds) {
        if (seconds <= 0) throw error{"seconds must be positive", 2};
        return hits * 100 / (int)seconds;
    }
`);
m.call('score', 12, 4);   // 300
ec.close();
```

## Creating a state

`EasyC.create(options)` loads the WebAssembly module (once per page or process) and returns a state. States share nothing. Options:

| Option | Meaning |
| --- | --- |
| `memoryLimit` | cap on the bytes the state allocates (default: unlimited) |
| `instructionLimit` | instructions per run: calls and loop iterations count (default: unlimited) |
| `limitMode` | `'error'` (default) stops a run at the limit; `'yield'` suspends it so `callAsync` and similar can give the event loop a turn |
| `stdout`, `stderr` | receive print output and error traces as text. Default: `process.stdout`/`stderr` in Node, `console.log`/`error` (line by line) elsewhere. `null` discards them |
| `readFile` | `(path) => string \| null`, the source of `loadFile()` and `import`. It must be synchronous, so fetch files before loading them. Without it, imports fail |
| `searchPaths` | directories searched for imports not found next to the importing file |
| `moduleArg` | passed to the Emscripten module factory the first time, e.g. `{ locateFile }` or `{ wasmBinary }` if `easyc-core.wasm` is served from elsewhere |

## Loading and calling

- `ec.load(name, src)` and `ec.loadFile(path)` compile a script and return a module.
- `module.call(name, ...args)` calls a function the script declares with `export`.
- `module.runMain(args)` runs `int main()` or `int main(string args[])` and returns its exit code.

Values cross as booleans, numbers, strings and, for `Bytes`, `Uint8Array`s. Integers are returned as numbers, or as `bigint` outside `Number`'s safe range, and a `bigint` may be passed for any integer parameter. Arguments are checked against the parameter types.

Errors are thrown as `EasyCError`, with these fields:
- `status`: `'load'`, `'runtime'`, `'memory'`, `'limit'` or `'arg'`
- `diagnostics`: each has `file`, `line`, `col`, `message`, and `text` with a source snippet
- for runtime errors: the script error's `code`, `trace`, `file`, `line` and `col`

## Host functions

`ec.registerNative(prototype, fn)` makes a JavaScript function callable from scripts loaded afterwards. The prototype is an EasyC declaration, such as `'string upper(string s)'`. A JavaScript exception becomes an EasyC error that scripts can catch, using the exception's numeric `code` if it has one. Natives may call back into script functions.

`ec.declare('const int MAX = 4; enum Mode { EASY, HARD };')` adds constants, enums and typedefs.

## Keeping a page responsive

With `limitMode: 'yield'`, use these instead of their synchronous versions:
- `callAsync`
- `runMainAsync`
- `session.evalAsync`

They run a script in slices of `instructionLimit` instructions and let the event loop run between slices. `ec.interrupt()` stops such a run: it rejects with status `'limit'`. A state runs one async call at a time. For long scripts, a web worker is still the better place.

## Sessions

`ec.session()` evaluates input the way `easyc repl` does:
- `eval(src)` returns `{ complete, value, type }`. `complete` is `false` when the input needs more lines.
- `type(expr)`, `load(path)`, `disassemble(name)` and `reset()` work like the REPL commands of the same names.

## Not supported yet

Host structs, handles and script function values cannot cross to JavaScript yet; the C API supports them. Imports must be served synchronously through `readFile`.

## Building

From the EasyC repository, with Emscripten:

```sh
cmake --preset wasm-emscripten -DCMAKE_BUILD_TYPE=Release
cmake --build --preset wasm-emscripten
cd build/wasm-emscripten/npm && npm pack
```

`ctest --preset wasm-emscripten` runs this package's tests (`wasm/test`) under Node.
