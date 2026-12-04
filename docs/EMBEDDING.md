# Embedding EasyC

EasyC is built to be embedded in C and C++ applications. The interpreter is a
library with one public header, `include/easyc.h`; the `easyc` command-line
tool is itself just a client of that header. This guide covers what the API
supports today (milestone 3). A complete example application lives in
[`examples/robot`](../examples/robot).

## States

Everything happens inside an `ec_State`. States are independent: they share
no globals, heap or registered functions, so an application can run several
side by side (one per thread at most; a state is not thread-safe).

```c
ec_Config cfg;
ec_config_init(&cfg);              /* always start from the defaults */
cfg.memory_limit = 16u << 20;      /* bytes; 0 = unlimited */
cfg.instruction_limit = 1000000;   /* per run; 0 = unlimited */
cfg.out = my_print;                /* where print() writes; NULL discards */
cfg.err = my_errors;               /* where uncaught errors and traces go */

ec_State *S = ec_new(&cfg);
/* ... */
ec_free(S);                        /* frees every module and object */
```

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
function, so a script that passes the wrong arguments to the host never runs.
`ec_diagnostic_format` renders a diagnostic as `file:line:col: error: ...`
with an optional source snippet.

## Native functions

A native function is a C function the script can call. Register it with an
EasyC prototype *before* loading the scripts that use it:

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

- The prototype is parsed by EasyC's own parser. Parameters and the result
  may be `bool`, `char`, `string` or any numeric type (the result may also be
  `void`). Pointers, arrays and structs cannot cross yet.
- Arguments are at stack indices `0..n-1`. A native that returns a value
  pushes it (`ec_push_int`, `ec_push_string`, ...) before returning `EC_OK`.
  The runtime checks the pushed value against the declared result type: a
  native declared `byte` that pushes 300 raises an error in the script.
- `return ec_throw(S, code, fmt, ...)` raises an EasyC `error` with that
  message and code. Scripts can catch it with `try`/`catch`; if they don't,
  the run ends with `EC_ERR_RUNTIME`.
- `ud` is passed through unchanged; use it for the host object.
- Natives cannot call back into scripts yet (`ec_call` inside a native
  returns `EC_ERR_ARG`). Script callbacks are planned for milestone 4.
- Names of built-in and library functions are reserved, and a script cannot
  define a function with the same name as a native.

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
where an `int` is expected, or 256 for a `byte`, returns `EC_ERR_ARG` with a
diagnostic, and the script does not run. The module's global variables are
initialized before the first call and keep their values between calls.

## Values

| EasyC type | On the value stack | Push | Read |
| --- | --- | --- | --- |
| `bool` | `EC_TYPE_BOOL` | `ec_push_bool` | `ec_to_bool` |
| integers, `char` | `EC_TYPE_INT` | `ec_push_int` | `ec_to_int` |
| `float`, `double` | `EC_TYPE_DOUBLE` | `ec_push_double` (or an int) | `ec_to_double` |
| `string` | `EC_TYPE_STRING` | `ec_push_string`, `ec_push_cstring` | `ec_to_string` |

- Index `0` is the bottom of the current frame (inside a native, its first
  argument); `-1` is the top. `ec_get_top` gives the frame's size and
  `ec_type_of` a value's type.
- `ec_to_string` returns NUL-terminated UTF-8 and its length (the text may
  contain NUL bytes). The pointer stays valid while the value is on the
  stack; copy the text if you need it longer.
- A `char` travels as its Unicode code point. A `ulong` above `INT64_MAX`
  travels as its bit pattern.

## Garbage collection and native code

The collector is non-moving mark-and-sweep. Values on the value stack are
roots, so a string a native pushes, or reads from its arguments, is safe while
it stays there. Native code must not keep a pointer from `ec_to_string` after
the value leaves the stack. (Longer-lived references to script values, such
as handles that a host stores, are planned for milestone 4.)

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

`memory_limit` caps the bytes the state allocates (including the state
itself); the collector runs before the limit is reported. `instruction_limit`
bounds each run, and `ec_interrupt()` (safe to call from a signal handler or
another thread) stops the running script at the next safe point. Neither
error can be caught by the script. Limits help contain misbehaving scripts,
but they are not a complete sandbox.
