# Embedding EasyC

EasyC is built to be embedded in C and C++ applications. The interpreter is a
library with one public header, `include/easyc.h`; the `easyc` command-line
tool is itself just a client of that header. This guide covers what the API
supports today. Complete example applications are in
[`examples/`](../examples/README.md): a scripted robot, a scheduler that runs
untrusted scripts side by side, and a warehouse with hot-reloaded rules and
an in-app console.

## Linking

Install EasyC (`cmake --install`, see the README) and link it with CMake or
pkg-config:

```cmake
find_package(easyc 0.1 REQUIRED)                  # COMPONENTS static/shared to require one
target_link_libraries(app PRIVATE easyc::easyc)   # the shared library if installed, else the static one
```

```sh
cc app.c $(pkg-config --cflags --libs easyc)          # or easyc-static
```

Code that links the static library must be compiled with `EC_STATIC`
defined. `easyc::static` and `easyc-static.pc` define it for you. Without it,
Windows builds expect the DLL's `__declspec(dllimport)` symbols. With
`add_subdirectory` or `FetchContent`, the same `easyc::` targets exist
without installing. The library's only dependency is the C math library
(`-lm` where it is separate). `0.x` versions are compatible only within
the same minor version, and the package version file enforces that.

## States

Everything happens inside an `ec_State`. States are independent: they share
no globals, heap, host types or registered functions, so an application can
run several side by side (one per thread at most; a state is not
thread-safe).

```c
ec_Config cfg;
ec_config_init(&cfg);              /* always start from the defaults */
cfg.memory_limit = 16u << 20;      /* bytes; 0 = unlimited */
cfg.instruction_limit = 1000000;   /* per run; 0 = unlimited */
cfg.out = my_print;                /* where print() writes; NULL discards */
cfg.err = my_errors;               /* where uncaught errors and traces go */
cfg.hash_seed = random_u64();      /* for map keys; see "Isolation" */

ec_State *S = ec_new(&cfg);
/* ... */
ec_free(S);                        /* frees every module, object and reference */
```

### Custom allocators

Every byte the library allocates goes through `cfg.alloc`, a Lua-style
`realloc` callback (`NULL` uses the C runtime). The library always passes the
block's old size, so an allocator needs no headers of its own, and
`memory_limit` is enforced on top of it:

```c
static void *my_alloc(void *ud, void *ptr, size_t old_size, size_t new_size) {
    if (new_size == 0) { pool_free(ud, ptr, old_size); return NULL; }
    return pool_realloc(ud, ptr, old_size, new_size);   /* NULL on failure */
}

cfg.alloc = my_alloc;
cfg.alloc_ud = &my_pool;
```

`ec_memory_used()` and `ec_memory_peak()` report what the state holds.

## Loading scripts

`ec_load` compiles source text; `ec_load_file` reads a file first. The core
library never touches the file system: `ec_load_file` calls the
`cfg.read_file` callback you provide (and `cfg.free_file` to release the
buffer), so a host decides where scripts come from (disk, an archive,
embedded data).

```c
static int read_file(void *ud, const char *path, char **data, size_t *len);
static void free_file(void *ud, char *data, size_t len);

cfg.read_file = read_file;
cfg.free_file = free_file;

ec_Module *m;
if (ec_load_file(S, "scripts/robot.ec", &m) != EC_OK) {
    /* parse and type errors are in ec_diagnostics() */
}
```

Loading type-checks the whole script, including every call to a native
function and every use of a host type, so a script that misuses the host's
interface never runs. `ec_diagnostic_format` renders a diagnostic as
`file:line:col: error: ...` with an optional source snippet.

### Imports

A script can `import "path";` other files (spec §9). Imported files are read
through the same `cfg.read_file` callback, so they come from wherever your
scripts come from. Without a `read_file` callback, imports fail with a
diagnostic.

An import path gets `.ec` added when its last component has no extension.
It is looked for next to the importing file first, then in each directory of
`cfg.search_paths`:

```c
static const char *const dirs[] = {"scripts/lib", "mods/shared"};
cfg.search_paths = dirs;   /* copied by ec_new */
cfg.nsearch_paths = 2;
```

For `import "util";` in `scripts/robot.ec`, EasyC asks `read_file` for
`scripts/util.ec`, then `scripts/lib/util.ec`, then `mods/shared/util.ec`.
Candidate paths are joined with `/` and normalized lexically (`.` and `x/..`
are removed, `\` becomes `/`), but symbolic links are not resolved. The
normalized path is the file's identifier: it is what `read_file` receives
and what diagnostics name. A `read_file` that serves a virtual file system
(an archive, embedded data) sees only these paths, and can refuse any of
them.

**Each file loads once per state.** A file imported by several scripts, in
the same `ec_load` or in later ones, is read and compiled once. Every
importer shares its exports and its global variables, and its global
initializers run once, before those of the files that import it. A file
that is already loaded is not read again (later loads check its declarations
from a copy of its source that the state keeps). `ec_load` and
`ec_load_file` always compile the source they are given as a new module,
even when a file with the same name is already loaded.

The returned module is the one for the source you passed. `ec_call` finds
the functions that this file exports. Imported files belong to the state,
and their initializers run on the first call into any module that imports
them. If an initializer fails, the files whose initializers did not finish
run them again on the next call.

### Top-level code

A file's global initializers and top-level statements (spec §5.0) run once,
in textual order. **`ec_load` does not run them.** They run at the first of
`ec_init_module`, `ec_run_main`, or `ec_call` on the module, after the
top-level code of the files it imports:

```c
ec_Module *m;
if (ec_load_file(S, "mods/config.ec", &m) == EC_OK &&
    ec_init_module(S, m) == EC_OK) {   /* runs config.ec's top-level code */
    ec_call(S, m, "on_start", 0);
}
```

Call `ec_init_module` when the moment a script's top-level code runs
matters, for example because it prints or calls native functions. It returns
`EC_OK` at once if the code has already run, and with `EC_LIMIT_YIELD` it may
return `EC_YIELD` like `ec_run_main` (finish it with `ec_resume`).

`ec_run_main` runs the top-level code and then `main`. A file without `main`
is a script: `ec_run_main` runs only its top-level code and reports exit
code 0. An uncaught error in top-level code is reported like one in `main`,
and its trace names `<top level>`.

## REPL sessions

`easyc repl` is built on a session API that any host can use, for example
to give its application a scripting console:

```c
ec_Session *sess = ec_session_new(S);
ec_EvalResult r;
ec_Status st = ec_session_eval(sess, line, strlen(line), &r);
if (st == EC_INCOMPLETE) {
    /* unbalanced brackets, an open string or comment, a trailing operator:
       read another line and evaluate both together */
} else if (st == EC_OK && r.has_value) {
    printf("%.*s : %s\n", (int)r.value_len, r.value, r.type); /* 42 : int */
}
/* errors: ec_diagnostics() for load errors (named "<input:N>", lines
   counted in the input), cfg.err for uncaught runtime errors */
ec_session_free(sess);
```

An input is declarations (variables, functions, types, imports), statements,
or one expression. Declarations stay visible to later inputs; statements
and expressions run at once, and an expression's value is formatted with
its type (`Point{ .x = 1, .y = 2 } : Point`; assignments show nothing). A
later declaration of a name hides the earlier one for later inputs, but
code compiled earlier keeps using the declaration it saw. Variables
declared inside a statement input, such as a `for` loop, are local to it. A
declaration whose initializer fails is dropped.

`ec_session_type` gives an expression's type without evaluating it,
`ec_session_load` brings in all of a file's declarations (exported or not;
its `main` does not run), and `ec_session_reset` forgets everything
declared so far. Each declaring input is a module of the state, which keeps
it until `ec_free`. Session runs obey the state's limits; a run that yields
returns `EC_YIELD` and must be finished with `ec_resume()` or `ec_cancel()`
before the next input.

## Disassembly

`ec_disassemble(S, module, func, out, ud)` writes a listing of a loaded
module's bytecode to `out`: every function, or only `func`. Each line has an
instruction's offset, source line and column, opcode and operands, with a
note naming the string, format, function or jump target an operand refers
to. `ec_session_disassemble(sess, name, out, ud)` lists the newest
definition of a function declared in a session. Both report a missing
function as a diagnostic and return `EC_ERR_ARG`. The format is meant for
people, and it can change between versions.

## Debugging

`ec_set_debug_hook(S, hook, ud)` installs a function that runs as scripts
execute; `easyc debug` is built on it (`cli/debug.c`). The hook receives an
`ec_DebugInfo` describing the event: where execution is (file, line,
function) and the frame depth. There are three kinds of event:

- `EC_DEBUG_LINE`: a source line is about to start. This also happens when a
  function is entered and on every loop iteration.
- `EC_DEBUG_RETURN`: a call returned to the middle of its caller's line.
- `EC_DEBUG_ERROR`: an error was raised and has not yet unwound. The info
  includes its message and code, and `caught` says whether a `catch` block
  will handle it.

The depth tells steps apart:

- step into: stop at the next event
- step over: stop at the next event at the same depth or less
- step out: stop at the next event at a smaller depth

The hook returns one of:

- `EC_DEBUG_CONTINUE`.
- `EC_DEBUG_PAUSE`: the run returns `EC_YIELD`, and `ec_resume()` continues
  from the same point. This lets a host with an event loop (a browser, an
  editor) keep the program stopped between events.
- `EC_DEBUG_STOP`: ends the run with `EC_ERR_LIMIT`.

Inside the hook, or while a paused run is suspended, the stack can be
inspected:

- `ec_debug_depth` and `ec_debug_frame` give each frame's function, file and
  line.
- `ec_debug_local` and `ec_debug_global` give each variable's name, type
  and value, formatted as in the REPL.

Variable tables are only compiled when the state is created with
`cfg.debug_info = 1`; otherwise frames are listed without variables.

Breakpoints are kept by the host. Two helpers resolve where they can go:

- `ec_debug_code_line` finds the first line with code at or after a line of
  a loaded file. The file can be named by its last path components.
- `ec_debug_function_line` gives the first line of a function.

`ec_debug_source` returns a loaded file's text.

The hook must not run scripts: `ec_call` and friends return `EC_ERR_ARG`
inside it. Without a hook, scripts run in a separate copy of the interpreter
loop that has no debug checks, so debugging support costs nothing. A hook
that a native function sets mid-run takes effect for runs that start or
resume afterwards.

## What the host provides

A host extends the language for its scripts with four kinds of
declarations. Make them all *before* loading the scripts that use them;
they cannot change while a script is running or suspended. Each one is
checked when it is made (errors are reported as diagnostics with the status
`EC_ERR_ARG`, and nothing is added), and scripts cannot redefine any of
them.

| Call | Declares |
| --- | --- |
| `ec_declare` | constants, enums and typedefs, in EasyC syntax |
| `ec_register_type` | plain-data structs, handle types and resource types |
| `ec_register_native` | native functions, by prototype |

### Constants, enums and typedefs

```c
ec_declare(S, "const int MAX_PLAYERS = 8;\n"
              "enum Mode { EASY, HARD };\n"
              "typedef void (*TickFn)(int dt);\n");
```

Constants must have constant values. Structs and functions are not allowed
here; use `ec_register_type` and `ec_register_native`. The `easyc` CLI uses
this to give every script `HOST_WINDOWS`, `HOST_MACOS`, `HOST_LINUX` and
`HOST_WASM` (bools; exactly one is true).

### Native functions

A native function is a C function the script can call. Register it with an
EasyC prototype:

```c
static ec_Status robot_move(ec_State *S, void *ud) {
    Robot *r = ud;
    int dx = (int)ec_to_int(S, 0);          /* argument 0 */
    if (abs(dx) > r->energy)
        return ec_throw(S, 1, "needs %d energy", abs(dx));
    r->x += dx;
    return EC_OK;
}

ec_register_native(S, "void robot_move(int dx)", robot_move, &robot);
```

- The prototype is parsed and checked by EasyC's own front end, and may use
  every type the host declared earlier.
- Parameters and the result may be `bool`, `char`, `string`, `Bytes`, any
  numeric type, a host struct (by value or through a pointer), a host handle
  (`File *`), or a function pointer type (a `typedef` name, or written inline
  as `int (*cb)(int)`) whose own parameters and result are among these. The result may also be `void`.
- Arguments are at stack indices `0..n-1`. A native that returns a value
  pushes it before returning `EC_OK`. The runtime checks the pushed value
  against the declared result type: a native declared `byte` that pushes 300
  raises an error in the script.
- `return ec_throw(S, code, fmt, ...)` raises an EasyC `error` with that
  message and code. Scripts can catch it with `try`/`catch`; if they don't,
  the run ends with `EC_ERR_RUNTIME`.
- `ud` is passed through unchanged; use it for the host object.
- A native may call back into scripts (see [Callbacks](#callbacks)).
- Names of built-in and library functions are reserved, and a native
  function cannot be used as a function pointer value (wrap it in a script
  function).

### Plain-data structs

A plain-data struct is shared with C by layout: the script uses it like any
struct, and the host reads and writes the matching C struct.

```c
typedef struct Vec2 { float x, y; } Vec2;

static const ec_TypeDesc vec2 = {
    .kind = EC_KIND_STRUCT, .name = "Vec2",
    .fields = "float x; float y;",
    .size = sizeof(Vec2),       /* checked against the declared members */
};
ec_register_type(S, &vec2);
ec_register_native(S, "Vec2 vadd(Vec2 a, Vec2 b)", nat_vadd, NULL);
ec_register_native(S, "void vscale(Vec2 *v, float k)", nat_vscale, NULL);
```

- Members may be numbers, `bool`, `char` (a 32-bit code point), fixed-size
  arrays of those, and host structs registered earlier. The C layout is the
  platform's natural one, as for the same members in C; `size` catches a
  mismatch.
- `ec_push_struct(S, "Vec2", &v)` pushes a copy; `ec_to_struct(S, i, "Vec2",
  &v)` copies a struct value, or the struct a pointer argument points to,
  into `v`.
- A `Vec2 *` argument points into script memory. `ec_store_struct(S, i,
  "Vec2", &v)` writes through it; it refuses a pointer to `const Vec2`. A
  NULL pointer, or one into an array that has since shrunk, makes these
  calls return `EC_ERR_ARG`; throw an error in that case.
- Struct values never alias host memory: the script works on its copy.

### Handles and resources

Scripts never hold raw native pointers. A host object is given to scripts
as a *handle*, an opaque type that scripts can only hold through a pointer
(`Robot *`), compare, store and pass back to the host. They cannot create
one, dereference it or look inside.

```c
static const ec_TypeDesc robot_type = {.kind = EC_KIND_HANDLE, .name = "Robot"};
ec_register_type(S, &robot_type);
ec_register_native(S, "Robot *get_robot()", get_robot, &robot);
ec_register_native(S, "void robot_move(Robot *r, int dx)", robot_move, NULL);

static ec_Status get_robot(ec_State *S, void *ud) {
    return ec_push_handle(S, "Robot", ud);       /* NULL pushes a NULL pointer */
}
static ec_Status robot_move(ec_State *S, void *ud) {
    Robot *r = ec_to_handle(S, 0, "Robot");      /* NULL if not a live Robot */
    if (!r) return ec_throw(S, 1, "no robot");
    ...
}
```

Pushing the same host object twice gives the script the same pointer, so
`get_robot() == get_robot()` holds.

A *resource* is a handle with a lifetime, such as an open file. The host
closes it when the script asks, and the runtime then refuses every further
use: passing a closed resource to any native raises an error before the
native runs.

```c
static const ec_TypeDesc file_type = {
    .kind = EC_KIND_RESOURCE, .name = "File",
    .finalize = file_finalize,   /* optional: an unclosed File was collected */
    .ud = &files,
};

static ec_Status file_close(ec_State *S, void *ud) {
    FILE *f = ec_close_handle(S, 0);   /* marks it closed, returns the object */
    if (!f) return ec_throw(S, 1, "not an open file");
    fclose(f);
    return EC_OK;
}
```

```c
void read_save_file() {
    File *file = file_open("save.dat");
    if (file == NULL) { return; }
    defer file_close(file);
    // ...
}
```

The finalizer runs for a resource that is collected, or still open when the
state is freed. It must not call into the API, and scripts should not rely
on it: use `defer`.

## Calling script functions

A script marks the functions the host may call with `export`:

```c
export int score(int hits, double seconds) { ... }
```

The host pushes the arguments (first argument first), calls, and reads the
result from the top of the stack:

```c
ec_push_int(S, 3);
ec_push_double(S, 4.5);
if (ec_call(S, m, "score", 2) == EC_OK) {
    printf("score: %lld\n", (long long)ec_to_int(S, -1));
    ec_pop(S, 1);
}
```

`ec_call` pops the arguments whether or not the call succeeds, and pushes a
result only if the function returns one. Arguments are checked: a string
where an `int` is expected, 256 for a `byte`, or a `Robot *` where a `File *`
is expected returns `EC_ERR_ARG` with a diagnostic, and the script does not
run. The module's global variables are initialized before the first call
and keep their values between calls.

### Function handles

A host that calls the same function often (once per frame, per event, per
record) can look it up once and call it through a handle:

```c
const ec_Function *on_tick = ec_find_function(S, m, "on_tick");  /* once, after loading */
if (!on_tick) { /* not found, not exported, or not callable: see ec_diagnostics() */ }
...
ec_push_int(S, tick);
if (ec_call_function(S, on_tick, 1) != EC_OK) { /* see ec_last_error() */ }
```

`ec_call_function` behaves exactly like `ec_call`: the same argument checks,
results, errors and yielding, and natives may use it too. It skips finding
the function by name and preparing its signature, so it is about twice as
fast for a small function (see [`bench/README.md`](../bench/README.md)).

Handles belong to the state. They stay valid until `ec_free()`, need no
release, and are not affected by the garbage collector: script functions
live as long as their module, and modules as long as the state. Looking up
the same function again returns the same handle. Use a handle only with the
state it came from.

## Callbacks

A script can pass a function to the host through a function pointer
parameter:

```c
ec_declare(S, "typedef int (*Compare)(int a, int b);");
ec_register_native(S, "int apply(Compare f, int a, int b)", apply, NULL);

static ec_Status apply(ec_State *S, void *ud) {
    ec_Status st;
    if (ec_is_null(S, 0)) return ec_throw(S, 1, "no function");
    ec_push_value(S, 1);               /* arguments for the callback */
    ec_push_value(S, 2);
    st = ec_call_value(S, 0, 2);       /* call the function at index 0 */
    if (st != EC_OK) return st;        /* let a script error propagate */
    return EC_OK;                      /* its result is on top: ours too */
}
```

`ec_call_value` works like `ec_call` for a function value: the arguments are
popped and the result pushed; the function value itself stays. A native
may also call any exported function with `ec_call`.

To keep a callback and call it later, take it as a handle with
`ec_to_function`. A handle needs no reference: the function cannot be
freed, and the function need not be exported.

```c
static const ec_Function *on_alert;  /* NULL until a script sets one */

static ec_Status when_low(ec_State *S, void *ud) {  /* void when_low(AlertFn f) */
    on_alert = ec_to_function(S, 0);   /* NULL for a NULL function pointer */
    return EC_OK;
}
/* ... later ... */
ec_push_int(S, energy);
ec_call_function(S, on_alert, 1);
```

`ec_push_function` does the opposite: it pushes a handle as a function
pointer value, to pass a script function to another script function.

If the called script function fails, `ec_call_value` returns the status to
the native, and `ec_last_error()` describes the error. A native that
returns that status passes the error on: the calling script sees the
original error (message, code and trace) and can catch it. A native that
handles the failure itself just carries on.

Calls nest freely (script → native → script → native …). Two rules keep
them safe:

- The instruction budget is shared: a callback that exhausts it stops, and
  so does every run above it.
- A script running inside a native cannot yield (C frames cannot be
  suspended); reaching the limit there is `EC_ERR_LIMIT`. See
  [Limits](#limits).

## Values

| EasyC type | On the value stack | Push | Read |
| --- | --- | --- | --- |
| `bool` | `EC_TYPE_BOOL` | `ec_push_bool` | `ec_to_bool` |
| integers, `char` | `EC_TYPE_INT` | `ec_push_int` | `ec_to_int` |
| `float`, `double` | `EC_TYPE_DOUBLE` | `ec_push_double` (or an int) | `ec_to_double` |
| `string` | `EC_TYPE_STRING` | `ec_push_string`, `ec_push_cstring` | `ec_to_string` |
| `Bytes` | `EC_TYPE_BYTES` | `ec_push_bytes` | `ec_to_bytes` |
| host struct | `EC_TYPE_STRUCT` | `ec_push_struct` | `ec_to_struct` |
| pointer to host struct | `EC_TYPE_POINTER` | (from scripts) | `ec_to_struct`, `ec_store_struct` |
| handle (`File *`) | `EC_TYPE_HANDLE` | `ec_push_handle` | `ec_to_handle`, `ec_close_handle` |
| function pointer | `EC_TYPE_FUNCTION` | `ec_push_function` | `ec_to_function`, `ec_call_value` |

- Index `0` is the bottom of the current frame (inside a native, its first
  argument); `-1` is the top. `ec_get_top` gives the frame's size,
  `ec_type_of` a value's type, `ec_is_null` whether a pointer, handle or
  function is NULL, and `ec_push_value` copies a value to the top.
- `ec_to_string` returns NUL-terminated UTF-8 and its length (the text may
  contain NUL bytes). The pointer stays valid while the value is on the
  stack; copy the text if you need it longer.
- `ec_to_bytes` returns the bytes of a `Bytes` value and their number, valid
  while the value is on the stack. `Bytes` and strings are different types:
  a string passed for a `Bytes` parameter is refused, and `ec_to_string` of
  a `Bytes` value reads as empty. A script's `to_bytes(v)` is `v`'s C layout
  in little-endian order, so on a little-endian host it can be copied into
  the matching C struct with `memcpy`:

  ```c
  static ec_Status save_slot(ec_State *S, void *ud) {   /* void save_slot(int n, Bytes data) */
      size_t n;
      const void *p = ec_to_bytes(S, 1, &n);
      SaveData d;
      if (n != sizeof d) return ec_throw(S, 1, "bad save data");
      memcpy(&d, p, sizeof d);
      ...
  }
  ```
- A `char` travels as its Unicode code point. A `ulong` above `INT64_MAX`
  travels as its bit pattern.
- Dynamic arrays, slices, maps and `Arena *` do not cross the API. A native
  declared with one is refused (`EC_ERR_ARG`), and an exported function
  that takes or returns one can be imported by other EasyC files but not
  called from C (`ec_call` returns `EC_ERR_ARG`). A host that needs a table
  exposes natives over its own.

## Garbage collection and references

The collector is non-moving mark-and-sweep. Values on the value stack are
roots, so a string a native pushes, or reads from its arguments, is safe
while it stays there.

To keep a value longer (a string, a handle), take a reference. A reference
keeps its value alive until it is released. (A callback is simpler to keep
as a function handle, which needs no reference: see [Callbacks](#callbacks).)

```c
ec_Ref *on_tick = ec_ref_new(S, 0);     /* the value at index 0 */
/* ... later, outside any run ... */
ec_push_ref(S, on_tick);
ec_push_int(S, dt);
ec_call_value(S, -2, 1);
ec_pop(S, 1);
/* ... when done ... */
ec_ref_release(S, on_tick);
```

Native code must not keep any other pointer to a script value (such as a
string's text) after the value leaves the stack. `ec_free` releases every
remaining reference.

Setting `cfg.gc_stress` makes the state collect before every allocation.
That is slow, but a value a native forgot to keep on the stack or in a
reference is freed at once instead of much later, so use it to test natives.

## Errors

Every API function returns an `ec_Status`:

| Status | Meaning |
| --- | --- |
| `EC_OK` | success |
| `EC_ERR_LOAD` | parse or type errors; see `ec_diagnostics()` |
| `EC_ERR_RUNTIME` | an uncaught EasyC error; see `ec_last_error()` |
| `EC_ERR_MEMORY` | `memory_limit` was exceeded (cannot be caught by scripts) |
| `EC_ERR_LIMIT` | `instruction_limit` was exceeded or `ec_interrupt()` was called |
| `EC_ERR_ARG` | the API was misused (bad arguments, unknown function, ...); see `ec_diagnostics()` |
| `EC_YIELD` | the run was suspended (`EC_LIMIT_YIELD`); see `ec_resume()` |

After a run fails, `ec_last_error()` describes the error exactly as a script
would see it in `catch`: its message, its code (`-1` for errors raised by the
runtime, such as division by zero), and its trace, plus the file, line and
column where it was raised:

```c
const ec_ErrorInfo *e = ec_last_error(S);
fprintf(stderr, "%s:%u: %s (code %d)\n%s", e->file, e->line, e->message, e->code, e->trace);
```

The same error is also written to `cfg.err` and added to the diagnostics. It
stays available until the next run.

## Limits

`memory_limit` caps the bytes the state allocates, including the state
itself, compiled modules, host declarations, references and the value
stack; the collector runs before the limit is reported. `instruction_limit`
is the budget of each run (calls and loop iterations count), and
`ec_interrupt()` (safe to call from a signal handler or another thread)
stops the running script at the next safe point. Neither error can be
caught by the script.

With `cfg.limit_mode = EC_LIMIT_YIELD`, a run that uses up its budget is
suspended instead of stopped: `ec_call` or `ec_run_main` returns
`EC_YIELD`, and `ec_resume()` continues it with a fresh budget. That keeps
a host responsive (a game frame, a browser event loop) while a long script
runs:

```c
ec_Status st = ec_run_main(S, m, &exit_code);
while (st == EC_YIELD) {
    do_other_work();
    st = ec_resume(S);     /* EC_OK when main returns: exit_code is set then */
}
```

While a run is suspended, the host may use the value stack, references and
the collector, but `ec_call` and `ec_run_main` return `EC_ERR_ARG`, and
types, declarations and natives cannot be added. `ec_cancel()` drops a
suspended run (its pending `defer`s do not run). When a call finishes after
being resumed, its result is pushed as `ec_call` would have.

## Isolation and capabilities

Limits are one part of isolating a script, not a sandbox by themselves.
This is how EasyC is designed to be contained, and what it does not do.

**No ambient authority.** A script can only affect the world through the
host. The language and its standard library have no file, network, process,
clock or environment access; `print` writes to `cfg.out`, which the host
controls (or discards); `ec_load_file` and `import` read only through
`cfg.read_file`.
Everything else a script can do is a native function the host chose to
register.

**Natives are capabilities.** Register only what a script needs, per state.
Prefer narrow functions (`save_slot(int n, string data)`) to general ones
(`write_file(string path, string data)`), and check arguments in the
native: the type checker guarantees types, not policy.

**Handles are unforgeable.** A script cannot create, dereference or alter a
handle; it can only pass back handles the host gave it. A handle is
therefore a capability to one object. Resources cannot be used after they
are closed, and the host's object is never exposed as a raw pointer.

**Memory safety inside the VM.** Script code cannot read or write outside
its own objects: pointers, slices and arrays are checked, integers do not
silently overflow, and every value is initialized. Plain-data structs are
copied in and out by layout, so a script never holds host memory.

**Bounded resources.** `memory_limit` bounds everything the state
allocates. `instruction_limit` bounds every run, including callbacks;
`ec_interrupt` stops a run from another thread. Call depth is bounded too
(deep recursion is a catchable error).

**Seeded map hashing.** The instruction budget counts a map operation as one
step, however long it takes. If a script could predict where keys land in a
map, it could choose keys that all collide and make each operation slow
while the budget saw one step. Map keys are therefore hashed with SipHash
under a secret seed. Set `cfg.hash_seed` from a real random source (for
example `getrandom` or `arc4random`) for untrusted scripts: when it is 0,
the state derives a seed from memory addresses, which may be predictable,
and always is in WebAssembly. The seed never changes what a script
computes or prints, because maps iterate in insertion order.

**Independent states.** States share nothing. Give scripts from different
sources different states, each with only the natives it needs.

What this does **not** protect against:

- Bugs or overly broad authority in native functions, which run with the
  host's full privileges. The native layer is the trust boundary; review it
  like any code that handles untrusted input.
- Memory the host allocates for scripts in its natives (it does not count
  against `memory_limit`), and time spent inside natives (it does not count
  against the instruction budget).
- Denial of service through the host's own resources, such as handles a
  script never closes (finalizers run only when the collector frees them).
- Side channels (timing, cache) and bugs in the interpreter itself. For
  hostile code, add operating-system isolation: run the interpreter in a
  separate process with reduced privileges, or in a WebAssembly runtime.
