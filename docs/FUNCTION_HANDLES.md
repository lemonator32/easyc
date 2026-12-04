# Design: function handles for calling scripts from C

*Status: implemented, December 2026.*

This note proposes a faster way for host applications to call script
functions: look a function up once, then call it through a handle. It
follows from the embedding comparison in [`bench/README.md`](../bench/README.md),
the one place where EasyC was clearly behind Lua, Wren and Janet.

## The problem

A host calls an exported script function with `ec_call(S, m, "name", nargs)`.
Each call:

1. **Finds the function by name.** `ec_call` compares `name` with every
   function of the module using `strcmp`, and keeps scanning after it finds
   the match. The cost grows with the size of the module.
2. **Parses the function's signature string** (`"i(i)"` and the like) to
   learn its parameter and result types, three times per call.
3. Converts the arguments, enters the VM, and converts the result.

Measured with the embedding comparison host (`bench/compare/embed`), per call
from C into a one-line script function:

| Module | EasyC `ec_call` | Lua | Wren | Janet |
| --- | --- | --- | --- | --- |
| 3 functions | 94 ns | 37 ns | 32 ns | 31 ns |
| 203 functions | 937 ns | | | |

The others avoid both costs: Lua looks globals up in a hash table of interned
strings, and Wren and Janet give the host a handle to a function, resolved
once. Hosts that call scripts often (once per frame, per event, per record)
pay this cost on every call, and the 203-function row shows it growing with
ordinary script sizes.

## Part A: a faster `ec_call` (no API change)

When a module is loaded, build a hash index of its exported functions by
name. `ec_call` looks the name up in constant time and stops at the match.

Every existing host benefits without changing a line, and the cost no longer
depends on how many functions the module has.

*Done.* The index (`func_table` in `src/vm/module.h`) holds every function
of the module except its global initializers, and `ec_call` checks
`is_export` on the match, so its error messages are unchanged. Function
names are unique within a module, so a name has at most one match. Measured
with the embedding comparison host (best of 7 runs):

| Module | Before | After |
| --- | --- | --- |
| 3 functions | 94.5 ns | 87.9 ns |
| 203 functions | 806 ns | 93.1 ns |

The rest of the gap to Lua, Wren and Janet is mostly the parsing of the
signature on each call, which Part B removes.

## Part B: function handles

### API

```c
/* A script function that C can call, looked up once. Handles belong to the
 * state: they stay valid until ec_free(), need no release, and are never
 * moved or collected (functions live as long as their module, and modules
 * as long as the state). Looking up the same function again returns the
 * same handle. */
typedef struct ec_Function ec_Function;

/* The exported function `name` of module m. NULL, with a diagnostic, if
 * there is none, it is not exported, or its parameters or result cannot
 * cross between C and EasyC. */
EC_API const ec_Function *ec_find_function(ec_State *S, ec_Module *m, const char *name);

/* Call fn with the top nargs values, exactly as ec_call() does: the same
 * argument checks, results, errors, yielding and use inside natives. */
EC_API ec_Status ec_call_function(ec_State *S, const ec_Function *fn, int nargs);

/* A function pointer value on the stack (a callback a script passed in) as
 * a handle; NULL for a NULL function pointer or a value that is not a
 * function. The handle needs no ec_Ref to stay valid. */
EC_API const ec_Function *ec_to_function(const ec_State *S, int index);

/* Push fn as a function pointer value, for example to pass it to a script. */
EC_API ec_Status ec_push_function(ec_State *S, const ec_Function *fn);
```

A host's hot loop becomes:

```c
const ec_Function *on_tick = ec_find_function(S, m, "on_tick");   /* once, after loading */
if (!on_tick) { /* report ec_diagnostics(S) */ }
...
ec_push_int(S, tick);
if (ec_call_function(S, on_tick, 1) != EC_OK) { /* report ec_last_error(S) */ }
```

### Decisions

- **No release and no rooting.** Script functions are not garbage-collected
  objects: each lives in its module, and modules are freed only by
  `ec_free()` (a load that fails frees its modules, but never returns them to
  the host, and resetting a REPL session frees none). A handle can therefore
  be a plain pointer that stays valid until `ec_free()`. Wren makes hosts
  release every handle, and Janet makes them protect values they keep from
  the collector by hand; neither is needed here.
- **Errors at lookup time.** A missing, unexported, or uncallable function is
  reported once, by `ec_find_function`, instead of on every call.
- **Calls behave exactly like `ec_call`.** The arguments are still checked
  against the parameter types (an integer that does not fit is `EC_ERR_ARG`
  with a diagnostic), errors are reported through `ec_last_error()`, a call
  can yield and be resumed under `EC_LIMIT_YIELD`, and natives may call
  through handles. The only difference is that the lookup and signature
  parsing have already been done.
- **Simpler callbacks.** Today a host that keeps a callback a script gave it
  needs `ec_ref_new`, `ec_push_ref`, `ec_call_value` and `ec_ref_release`
  (see `examples/robot/robot_host.c`). With `ec_to_function` it keeps one
  pointer and calls it with `ec_call_function`. `ec_call_value` remains,
  for compatibility.
- **Naming.** `ec_find_function` and `ec_call_function` say what they do,
  match the existing `ec_call` / `ec_call_value`, and leave room for other
  `ec_*_function` operations later. `ec_Function` is the public, opaque
  type; the interpreter's own `ec_Func` stays internal.

### Implementation

Each `ec_Function` (`src/api/embed.h`) records its function and its parsed
signature: the parameter and result types and their slot counts. It is
allocated in the module's arena, so it lives exactly as long as the
function. `ec_call` and `ec_call_value` use the same record, so they stop
parsing signatures too.

*Change during implementation:* the records are built when a module is
loaded, for every function that has an exchange signature, instead of on
first use. Building them lazily would make `ec_to_function`, which takes a
`const ec_State *`, allocate, and its NULL would then also mean "out of
memory". A record is 64 bytes plus 24 per parameter (on 64-bit systems),
small next to the function's bytecode.

## Alternatives considered

- **Only speed up `ec_call` (Part A alone).** Fixes the growth with module
  size, but every call still hashes the name and parses the signature.
- **Wren-style handles that must be released.** Needed in Wren because its
  handles keep objects alive; EasyC functions are not collected, so release
  would only be a way for hosts to make mistakes.
- **Reusing `ec_Ref` and `ec_call_value`.** Works today for callbacks, but
  needs a reference per function and still parses the signature on every
  call, and there is no way to get a function value for an exported function
  without calling the script first.

## Plan

1. Part A: the per-module index of exported functions in `ec_call`. Measure
   with the 3- and 203-function modules above.
2. Part B: `ec_Function` and the four functions, with API tests for:
   - lookups that fail
   - calls with wrong argument types
   - errors and yielding through a handle
   - a handle obtained in one call and used in a later one
   - handles to callbacks from imported modules
3. Documentation: a section in [`EMBEDDING.md`](EMBEDDING.md); switch
   `examples/robot/robot_host.c` to `ec_to_function` for its callback; switch
   the embedding comparison host to handles (as its Wren and Janet hosts
   already use) and update the results in `bench/README.md`.

The expected effect is calls between today's 94 ns and the others' 31–37 ns.
That is to be measured, not assumed.

*Result:* the embedding comparison host, switched to handles, measures
47 ns per call from C into the script (from 93.5 ns), against 31–36 ns for
Lua, Wren and Janet. `ec_call` itself also no longer parses signatures:
by name, a call now takes about 62 ns with 3 or 203 functions in the module.
