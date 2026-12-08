/*
 * easyc.h - public C API for the EasyC interpreter.
 *
 * This is the only installed header. Everything else under src/ is internal.
 *
 * Status: milestone 4 (embedding). The ABI is NOT frozen until v1.0;
 * expect additions and changes. ec_Config is versioned by struct_size so that
 * new fields can be appended without breaking older hosts.
 */
#ifndef EASYC_H
#define EASYC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EC_VERSION_MAJOR 0
#define EC_VERSION_MINOR 1
#define EC_VERSION_PATCH 0
#define EC_VERSION_STRING "0.1.0-dev"

/* Symbol visibility. Define EC_STATIC when linking the static library
 * (the CMake target does this for you). */
#if defined(EC_STATIC)
#  define EC_API
#elif defined(_WIN32) || defined(__CYGWIN__)
#  if defined(EC_BUILDING_DLL)
#    define EC_API __declspec(dllexport)
#  else
#    define EC_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define EC_API __attribute__((visibility("default")))
#else
#  define EC_API
#endif

typedef struct ec_State ec_State;
typedef struct ec_Module ec_Module;

typedef enum ec_Status {
    EC_OK = 0,
    EC_ERR_LOAD,     /* parse / macro / type errors: see ec_diagnostics() */
    EC_ERR_RUNTIME,  /* uncaught EasyC error */
    EC_ERR_MEMORY,   /* allocation failed or memory_limit exceeded */
    EC_ERR_LIMIT,    /* instruction_limit exceeded (limit_mode == EC_LIMIT_ERROR) */
    EC_ERR_ARG,      /* invalid argument passed to the API */
    EC_YIELD,        /* instruction_limit reached in EC_LIMIT_YIELD mode; call ec_resume() */
    EC_INCOMPLETE    /* REPL: input needs more lines */
} ec_Status;

/*
 * Allocator callback (Lua-style). Must behave like:
 *   new_size == 0 : free ptr (may be NULL), return NULL
 *   otherwise     : realloc ptr (NULL = fresh block) from old_size to new_size;
 *                   return NULL on failure and leave ptr untouched.
 * old_size is 0 when ptr is NULL.
 */
typedef void *(*ec_AllocFn)(void *ud, void *ptr, size_t old_size, size_t new_size);

/* Output sink: receives raw UTF-8 bytes (not NUL-terminated). */
typedef void (*ec_WriteFn)(void *ud, const char *data, size_t len);

/* Read a whole source file. On success store a buffer and its length and
 * return 0; return nonzero if the file cannot be read. EasyC passes the
 * buffer back to ec_FreeFileFn once it is done with it. */
typedef int (*ec_ReadFileFn)(void *ud, const char *path, char **data, size_t *len);
typedef void (*ec_FreeFileFn)(void *ud, char *data, size_t len);

typedef enum ec_LimitMode {
    EC_LIMIT_ERROR = 0, /* exceeding instruction_limit stops execution with EC_ERR_LIMIT */
    EC_LIMIT_YIELD = 1  /* exceeding instruction_limit suspends with EC_YIELD */
} ec_LimitMode;

typedef struct ec_Config {
    size_t       struct_size;       /* set by ec_config_init(); enables forward compat */
    ec_AllocFn   alloc;             /* NULL = C runtime realloc/free */
    void        *alloc_ud;
    size_t       memory_limit;      /* bytes; 0 = unlimited */
    uint64_t     instruction_limit; /* 0 = unlimited */
    ec_LimitMode limit_mode;
    ec_WriteFn   out;               /* print output; NULL = discard */
    ec_WriteFn   err;               /* error traces; NULL = discard */
    void        *io_ud;             /* passed to out and err */
    /* Source file access for ec_load_file() and `import`. The core library
     * never touches the file system itself; with NULL read_file,
     * ec_load_file() and imports fail. read_file may serve any virtual file
     * system: paths are those of the importing file joined with the import
     * path (see ec_load()). */
    ec_ReadFileFn read_file;
    ec_FreeFileFn free_file;        /* may be NULL if read_file's buffers need no freeing */
    void         *file_ud;          /* passed to read_file and free_file */
    /* Directories searched for imports not found next to the importing file,
     * in order (copied by ec_new). */
    const char *const *search_paths;
    size_t             nsearch_paths;
    /* Debug aid: collect garbage at every allocation point (very slow; it
     * exposes host code that keeps script values without a reference). */
    int                gc_stress;
    /* Compile tables of local variables, so that a debug hook can inspect
     * them (ec_debug_local). Costs memory per loaded function. */
    int                debug_info;
    /* Seed for hashing map keys. Map order never depends on it (maps keep
     * insertion order); it keeps scripts from choosing keys that collide,
     * which would make map operations slow while the instruction budget
     * counts them as one step each. With 0, the state derives a seed from
     * addresses, which may be predictable (always under WebAssembly): hosts
     * that run untrusted scripts should set it from a random source. */
    uint64_t           hash_seed;
    /* New fields are appended here. */
} ec_Config;

/* Fill cfg with defaults. Always call this before setting fields. */
EC_API void ec_config_init(ec_Config *cfg);

/* Create an interpreter state. cfg may be NULL for defaults. Returns NULL if
 * cfg is invalid (e.g. struct_size == 0) or the state cannot be allocated
 * within memory_limit. One state per thread; states share nothing. */
EC_API ec_State *ec_new(const ec_Config *cfg);
EC_API void      ec_free(ec_State *S);

EC_API const char *ec_version(void);
EC_API const char *ec_status_name(ec_Status status);

/* Bytes currently allocated by S (including S itself), and the high-water mark. */
EC_API size_t ec_memory_used(const ec_State *S);
EC_API size_t ec_memory_peak(const ec_State *S);

/* Request that running code stop at the next safe point. Safe to call from a
 * signal handler or another thread. */
EC_API void ec_interrupt(ec_State *S);

/* Run a full garbage collection now (outside of running code). */
EC_API void   ec_collect_garbage(ec_State *S);
/* Number of collections run so far. */
EC_API size_t ec_gc_count(const ec_State *S);

/* ---- Diagnostics -------------------------------------------------------- */

typedef enum ec_Severity {
    EC_SEV_ERROR = 0,
    EC_SEV_WARNING,
    EC_SEV_NOTE
} ec_Severity;

/* Positions are 1-based; columns count Unicode code points. 0 means unknown.
 * end_line/end_col give an exclusive end; end_line == 0 means a point. */
typedef struct ec_Diagnostic {
    ec_Severity severity;
    const char *file;    /* may be NULL */
    uint32_t    line, col;
    uint32_t    end_line, end_col;
    const char *message;
} ec_Diagnostic;

/* Diagnostics accumulated since the last ec_clear_diagnostics(). The array is
 * owned by S and is valid until the next API call that may add diagnostics. */
EC_API const ec_Diagnostic *ec_diagnostics(const ec_State *S, size_t *count);
EC_API void                 ec_clear_diagnostics(ec_State *S);

#define EC_FORMAT_COLOR      0x1u /* ANSI colors */
#define EC_FORMAT_NO_SNIPPET 0x2u /* header line only */

/* Render "file:line:col: error: message" plus a source snippet with a caret
 * (if src is given). snprintf semantics: writes at most buf_size bytes
 * including the NUL, and returns the full length excluding the NUL. */
EC_API size_t ec_diagnostic_format(const ec_Diagnostic *d, const char *src, size_t src_len,
                                   unsigned flags, char *buf, size_t buf_size);

/* ---- Loading and running ------------------------------------------------ */

/* Compile src (UTF-8, len bytes) as module `name`. On EC_ERR_LOAD, details
 * are in ec_diagnostics().
 *
 * Imports (spec 9): `import "path";` loads path, with ".ec" added when its
 * last component has no extension, from the importing file's directory
 * (taken from `name` for src itself), then from each search path. A
 * candidate is the directory joined with the path and normalized lexically
 * ("a/./b/../c" is "a/c", '\\' becomes '/'); that string is the file's
 * identifier, is passed to read_file, and names it in diagnostics. A file is
 * loaded once per state: later imports of the same identifier, in this or a
 * later ec_load, share its module, exports and globals. The returned module
 * is src's; imported files' modules belong to the state too. */
EC_API ec_Status ec_load(ec_State *S, const char *name, const char *src, size_t len,
                         ec_Module **out);

/* Set the arguments passed to `int main(string args[])`. The strings are
 * copied when main starts; argv must stay valid until then. */
EC_API ec_Status ec_set_args(ec_State *S, int argc, const char *const *argv);

/* Read `path` with the configured read_file callback and compile it, as
 * ec_load() does. Fails with EC_ERR_LOAD (and a diagnostic) if the file
 * cannot be read or no read_file callback is configured. */
EC_API ec_Status ec_load_file(ec_State *S, const char *path, ec_Module **out);

/* Development aid: write a listing of the bytecode of function `func` of
 * module m (every function, including "<top level>", if func is NULL) to out.
 * The format is for people and may change. EC_ERR_ARG (with a diagnostic)
 * if there is no such function. */
EC_API ec_Status ec_disassemble(ec_State *S, const ec_Module *m, const char *func,
                                ec_WriteFn out, void *ud);

/* Run the module's `int main()` or `int main(string args[])`; its return
 * value is stored in *exit_code. The module's top-level code (and that of
 * the files it imports) runs first if it has not run yet. A module without
 * main is a script: only its top-level code runs, and *exit_code is 0.
 * (With EC_LIMIT_YIELD, a run that returns
 * EC_YIELD stores the exit code when ec_resume() finishes it; exit_code must
 * stay valid until then.) */
EC_API ec_Status ec_run_main(ec_State *S, ec_Module *m, int *exit_code);

/* Run the module's top-level code (its global initializers and top-level
 * statements, after those of the files it imports) if it has not run yet.
 * ec_load does not run it: it runs here, or before the first ec_call or
 * ec_run_main on the module, whichever comes first, and only once. Returns
 * EC_OK at once if it has already run. (With EC_LIMIT_YIELD it may return
 * EC_YIELD; finish it with ec_resume().) */
EC_API ec_Status ec_init_module(ec_State *S, ec_Module *m);

/* Continue a run that returned EC_YIELD, with a fresh instruction budget.
 * Returns what the run returns next: EC_OK when it finishes (ec_call's
 * result is then pushed), EC_YIELD again, or an error. While a run is
 * suspended, ec_call and ec_run_main return EC_ERR_ARG. */
EC_API ec_Status ec_resume(ec_State *S);

/* Abandon a suspended run (its pending defers do not run). */
EC_API void ec_cancel(ec_State *S);

/* ---- Exchanging values ---------------------------------------------------
 *
 * Values pass between C and EasyC on a value stack owned by the state.
 * Values on the stack are safe from the garbage collector; a string returned
 * by ec_to_string() stays valid while its value is on the stack.
 *
 * Indices: 0 is the bottom of the current frame (inside a native function,
 * its first argument), and negative indices count down from the top (-1 is
 * the top value). Every EasyC integer type (and char, as a code point)
 * travels as EC_TYPE_INT; float and double as EC_TYPE_DOUBLE. A ulong
 * above INT64_MAX travels as its bit pattern.
 */

typedef enum ec_ValueType {
    EC_TYPE_NONE = 0, /* no value at that index */
    EC_TYPE_BOOL,
    EC_TYPE_INT,
    EC_TYPE_DOUBLE,
    EC_TYPE_STRING,
    EC_TYPE_STRUCT,   /* a plain-data host struct (ec_register_type) */
    EC_TYPE_POINTER,  /* a pointer to a host struct in script memory (may be NULL) */
    EC_TYPE_HANDLE,   /* a handle to a host object (`File *`; may be NULL) */
    EC_TYPE_FUNCTION, /* a script function pointer (may be NULL) */
    EC_TYPE_BYTES     /* Bytes: immutable binary data (not text) */
} ec_ValueType;

/* Number of values in the current frame. */
EC_API int  ec_get_top(const ec_State *S);
/* Remove the top n values (all of them if n exceeds the frame). */
EC_API void ec_pop(ec_State *S, int n);

/* Push a value. Return EC_ERR_MEMORY if the stack cannot grow. */
EC_API ec_Status ec_push_bool(ec_State *S, int b);
EC_API ec_Status ec_push_int(ec_State *S, int64_t v);
EC_API ec_Status ec_push_double(ec_State *S, double v);
/* Copies len bytes (UTF-8; may contain NUL). */
EC_API ec_Status ec_push_string(ec_State *S, const char *s, size_t len);
EC_API ec_Status ec_push_cstring(ec_State *S, const char *s);
/* Push a Bytes value: copies len bytes of any value. */
EC_API ec_Status ec_push_bytes(ec_State *S, const void *data, size_t len);

EC_API ec_ValueType ec_type_of(const ec_State *S, int index);
/* Read a value. A value of another type reads as 0 / 0.0 / "" (an int reads
 * as a double too). */
EC_API int         ec_to_bool(const ec_State *S, int index);
EC_API int64_t     ec_to_int(const ec_State *S, int index);
EC_API double      ec_to_double(const ec_State *S, int index);
/* NUL-terminated text; *len (if given) receives the length in bytes. */
EC_API const char *ec_to_string(const ec_State *S, int index, size_t *len);
/* The bytes of a Bytes value; *len (if given) receives their number. Valid
 * while the value is on the stack, like ec_to_string's text. */
EC_API const void *ec_to_bytes(const ec_State *S, int index, size_t *len);

/* Is the value at `index` a NULL pointer, handle or function pointer? */
EC_API int ec_is_null(const ec_State *S, int index);

/* Push a copy of the value at `index`. */
EC_API ec_Status ec_push_value(ec_State *S, int index);

/* Long-lived references. A value on the stack is only safe from the
 * collector while it stays there; to keep one longer (a callback, a
 * handle), take a reference and release it when done. References belong to
 * the state, and ec_free() releases any that remain. */
typedef struct ec_Ref ec_Ref;
/* NULL if there is no value at `index` or memory runs out. */
EC_API ec_Ref   *ec_ref_new(ec_State *S, int index);
EC_API ec_Status ec_push_ref(ec_State *S, const ec_Ref *ref);
EC_API void      ec_ref_release(ec_State *S, ec_Ref *ref);

/* ---- Calling script functions --------------------------------------------- */

/* Call the function `name` that module m declares with `export`. Its
 * arguments are the top nargs values (first argument deepest); they are
 * popped, and the result (if the function returns one) is pushed.
 * Parameters and the result must be types that can cross between C and
 * EasyC (see ec_register_native).
 * Argument types are checked (integers must fit the parameter's type):
 * a mismatch returns EC_ERR_ARG with a diagnostic. An uncaught error
 * returns EC_ERR_RUNTIME (see ec_last_error()). */
EC_API ec_Status ec_call(ec_State *S, ec_Module *m, const char *name, int nargs);

/* Call the function value (EC_TYPE_FUNCTION) at fn_index, for example a
 * callback a script passed to a native function, with the top nargs values
 * as arguments, as ec_call does. The function value itself stays on the
 * stack (unless it was one of the arguments). A value that is not a
 * function, or a NULL function pointer, returns EC_ERR_ARG with a
 * diagnostic (a native can check ec_is_null first and ec_throw instead).
 *
 * Both ec_call and ec_call_value may be used inside a native function. An
 * uncaught error in the called function is then returned to the native
 * (ec_last_error() describes it); if the native returns that status, the
 * error continues to propagate in the calling script, where it can be caught
 * with try/catch. A run started from inside a native cannot yield: reaching
 * instruction_limit there stops it with EC_ERR_LIMIT. */
EC_API ec_Status ec_call_value(ec_State *S, int fn_index, int nargs);

/* Function handles: a script function looked up once and then called
 * without finding it by name again. Handles belong to the state: they stay
 * valid until ec_free(), need no release, and are never moved or collected
 * (functions live as long as their module, and modules as long as the
 * state). Looking up the same function again returns the same handle. A
 * handle must only be used with the state it came from. */
typedef struct ec_Function ec_Function;

/* The exported function `name` of module m. NULL, with a diagnostic, if
 * there is none, it is not exported, or its parameters or result cannot
 * cross between C and EasyC. */
EC_API const ec_Function *ec_find_function(ec_State *S, ec_Module *m, const char *name);

/* Call fn with the top nargs values, exactly as ec_call() does: the same
 * argument checks, results, errors, yielding and use inside natives. A NULL
 * fn (a failed ec_find_function) returns EC_ERR_ARG with a diagnostic, after
 * popping the arguments. */
EC_API ec_Status ec_call_function(ec_State *S, const ec_Function *fn, int nargs);

/* The function pointer value at `index` (a callback a script passed in) as
 * a handle; NULL for a NULL function pointer or a value that is not a
 * function. The handle needs no ec_Ref to stay valid. */
EC_API const ec_Function *ec_to_function(const ec_State *S, int index);

/* Push fn as a function pointer value, for example to pass it to a script.
 * A NULL fn pushes a NULL function pointer, which converts to any function
 * pointer type. */
EC_API ec_Status ec_push_function(ec_State *S, const ec_Function *fn);

/* ---- Native functions -------------------------------------------------------
 *
 * A native function receives its arguments at stack indices 0..n-1 and, if
 * it returns a value, pushes it before returning EC_OK. To raise an EasyC
 * error (catchable by try/catch in the script) return ec_throw(...). It may
 * call script functions with ec_call() or ec_call_value().
 */
typedef ec_Status (*ec_NativeFn)(ec_State *S, void *ud);

/* Make `fn` callable from scripts loaded afterwards. The prototype is an
 * EasyC function declaration without a body, e.g. "int clamp_hp(int hp)".
 * Parameters and the result may be bool, char, string, Bytes, numbers, host
 * structs (by value or pointer), host handles (`File *`) and function
 * pointers whose own types are among these; the result may also be void.
 * Types the host declared earlier (ec_register_type, ec_declare) can be
 * used. Returns EC_ERR_ARG with a diagnostic if the prototype is invalid or
 * the name is taken. */
EC_API ec_Status ec_register_native(ec_State *S, const char *prototype, ec_NativeFn fn,
                                    void *ud);

/* Raise an error from a native function: `return ec_throw(S, 7, "no %s", x);`
 * The script sees an `error` with this message and code. */
EC_API ec_Status ec_throw(ec_State *S, int code, const char *fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;

/* ---- Host types and declarations ---------------------------------------------
 *
 * Declarations the host makes are visible to every script loaded afterwards
 * and to later native prototypes. Scripts cannot redefine them.
 */

typedef enum ec_HostTypeKind {
    EC_KIND_STRUCT = 1, /* plain-data struct shared with C by layout */
    EC_KIND_HANDLE,     /* opaque handle to a host object; scripts hold `Name *` */
    EC_KIND_RESOURCE    /* a handle with a lifetime: closed explicitly (ec_close_handle) */
} ec_HostTypeKind;

/* Called for a resource that is collected, or still open when the state is
 * freed. It must not call into the API. */
typedef void (*ec_FinalizeFn)(void *ud, void *ptr);

typedef struct ec_TypeDesc {
    ec_HostTypeKind   kind;
    const char   *name;
    /* EC_KIND_STRUCT: the members as EasyC declarations, e.g.
     * "float x; float y;". Members may be numbers, bool, char (a 32-bit code
     * point), fixed-size arrays of those, and host structs registered
     * earlier; the C layout is the platform's natural one, as for the
     * matching C struct. */
    const char   *fields;
    size_t        size;     /* EC_KIND_STRUCT: sizeof the C struct, checked if nonzero */
    ec_FinalizeFn finalize; /* EC_KIND_RESOURCE: optional */
    void         *ud;       /* passed to finalize */
} ec_TypeDesc;

/* Register a host type. Returns EC_ERR_ARG with a diagnostic if the
 * description is invalid or the name is taken. Host types, declarations and
 * native functions cannot be added while a run is in progress or
 * suspended. */
EC_API ec_Status ec_register_type(ec_State *S, const ec_TypeDesc *desc);

/* Declare constants, enums and typedefs for every script, in EasyC syntax:
 *   ec_declare(S, "const int MAX_PLAYERS = 8; enum Mode { EASY, HARD };");
 * Constants must have constant values. Returns EC_ERR_ARG with a diagnostic
 * if the declarations are invalid; nothing is declared then. */
EC_API ec_Status ec_declare(ec_State *S, const char *decls);

/* Push a copy of the C struct `data` as a value of host struct type `type`. */
EC_API ec_Status ec_push_struct(ec_State *S, const char *type, const void *data);
/* Copy the host struct at `index` (a struct value, or a non-NULL pointer to
 * one) into the C struct `out`. Returns EC_ERR_ARG if the value is not of
 * type `type` or is a NULL pointer. */
EC_API ec_Status ec_to_struct(const ec_State *S, int index, const char *type, void *out);
/* Store the C struct `data` through the pointer at `index` (not a pointer
 * to const). Returns EC_ERR_ARG if that is not possible. */
EC_API ec_Status ec_store_struct(ec_State *S, int index, const char *type, const void *data);

/* Push a handle of host type `type` to the host object `ptr` (NULL pushes a
 * NULL pointer of that type). */
EC_API ec_Status ec_push_handle(ec_State *S, const char *type, void *ptr);
/* The host object of the handle at `index`, or NULL if the value is not an
 * open handle of type `type` (NULL accepts any handle type). A native
 * never receives a closed resource: passing one raises an error first. */
EC_API void     *ec_to_handle(const ec_State *S, int index, const char *type);
/* Close the resource at `index` and return its object for the host to
 * release (NULL if it is not an open resource). Its finalizer will not
 * run, and passing it to a native function from now on raises an error. */
EC_API void     *ec_close_handle(ec_State *S, int index);

/* ---- Errors ------------------------------------------------------------------ */

/* The uncaught error that ended the last run, as a script would see it.
 * Owned by S; valid until the next run. NULL if the last run succeeded. */
typedef struct ec_ErrorInfo {
    ec_Status   status;  /* EC_ERR_RUNTIME, EC_ERR_MEMORY or EC_ERR_LIMIT */
    const char *message;
    int         code;    /* the error's code (-1 for errors raised by the runtime) */
    const char *trace;   /* "    at fn (file:line:col)" lines, innermost first */
    const char *file;
    uint32_t    line, col;
} ec_ErrorInfo;

EC_API const ec_ErrorInfo *ec_last_error(const ec_State *S);

/* ---- REPL sessions ------------------------------------------------------------
 *
 * A session evaluates EasyC one input at a time, as `easyc repl` does. An
 * input is either declarations (variables, functions, types, imports),
 * which stay visible to later inputs, or statements, or one expression,
 * which run at once. An expression's value is reported with its type.
 * A later declaration of a name hides the earlier one for later inputs;
 * code compiled earlier keeps using the declaration it saw. Variables
 * declared inside a statement input are local to that input.
 *
 * Output (print) goes to cfg.out and uncaught errors to cfg.err, as for
 * any run; load errors are in ec_diagnostics(), named "<input:N>" with
 * lines counted from 1 in the input. Inputs are modules of the state
 * (ec_load), so they stay in memory until ec_free, also after
 * ec_session_reset.
 */
typedef struct ec_Session ec_Session;

typedef struct ec_EvalResult {
    int         has_value; /* the input was an expression of a non-void type (not an
                              assignment or ++/--) */
    const char *type;      /* its type ("int", "Point", "int[]") */
    const char *value;     /* its value: 42, "text", Point{ .x = 1, .y = 2 } */
    size_t      value_len;
} ec_EvalResult; /* the strings belong to the session, until its next call */

EC_API ec_Session *ec_session_new(ec_State *S); /* NULL if out of memory */
EC_API void        ec_session_free(ec_Session *sess);

/* Evaluate one input. Returns EC_INCOMPLETE (doing nothing) if the input
 * cannot be complete yet: unbalanced brackets, an unterminated string,
 * character or comment, or a trailing operator; read another line and
 * call again with both. Otherwise like ec_load (EC_ERR_LOAD) followed by
 * a run (EC_ERR_RUNTIME, ...). If the run yields (EC_LIMIT_YIELD),
 * EC_YIELD is returned: finish it with ec_resume() or ec_cancel() before
 * the next input; its value is not reported. out may be NULL. */
EC_API ec_Status ec_session_eval(ec_Session *sess, const char *src, size_t len,
                                 ec_EvalResult *out);

/* The type of an expression, without evaluating it, as a NUL-terminated
 * name in buf (snprintf semantics). EC_ERR_LOAD if it does not check. */
EC_API ec_Status ec_session_type(ec_Session *sess, const char *expr, size_t len, char *buf,
                                 size_t buf_size);

/* Load a file (through cfg.read_file) into the session: all its top-level
 * declarations become visible to later inputs, exported or not, and its
 * global initializers run. Its main does not run. */
EC_API ec_Status ec_session_load(ec_Session *sess, const char *path);

/* Disassemble (ec_disassemble) the function `name` that later inputs would
 * call. EC_ERR_ARG with a diagnostic if there is none. */
EC_API ec_Status ec_session_disassemble(ec_Session *sess, const char *name, ec_WriteFn out,
                                        void *ud);

/* Forget every declaration made so far (later inputs start empty). */
EC_API void ec_session_reset(ec_Session *sess);

/* ---- Debugging ------------------------------------------------------------------
 *
 * A debug hook is called as scripts run, so that a debugger (such as
 * `easyc debug`) can implement breakpoints and stepping, and inspect the
 * stack and local variables while the hook runs. Without a hook, scripts
 * run at full speed; with one, every instruction checks for events.
 *
 * EC_DEBUG_LINE: the run is about to execute the first instruction of a
 * source line: when the line differs from the last one reported in the
 * same frame, when a function starts, and when a loop jumps back (even to
 * the same line).
 *
 * EC_DEBUG_RETURN: a call returned and its caller is about to continue in
 * the middle of a line (when the caller continues at a new line, that is a
 * line event instead). The frame depth (ec_debug_depth) tells steps apart:
 * a step "over" waits for a line at the same depth or less (or a return
 * below it), a step "out" for a line or return at a smaller depth.
 *
 * EC_DEBUG_ERROR: a catchable error was raised (by the runtime or by
 * `throw`), before it unwinds: the frames are those of the raise.
 * info->caught says whether a catch block in an active frame will handle
 * it (errors that cross a native function count as passing through it).
 */

typedef enum ec_DebugEvent {
    EC_DEBUG_LINE = 1,
    EC_DEBUG_ERROR,
    EC_DEBUG_RETURN
} ec_DebugEvent;

typedef enum ec_DebugAction {
    EC_DEBUG_CONTINUE = 0,
    /* Suspend the run: it returns EC_YIELD, and ec_resume() continues it
     * from the same instruction without reporting the event again. Only a
     * top-level run can pause; in a run started by a native function this
     * acts like EC_DEBUG_CONTINUE. */
    EC_DEBUG_PAUSE,
    /* End the run with EC_ERR_LIMIT ("stopped by the debugger"), as
     * ec_interrupt() does; catch blocks and defers do not run. */
    EC_DEBUG_STOP
} ec_DebugAction;

typedef struct ec_DebugInfo {
    ec_DebugEvent event;
    const char   *file;      /* where execution is: the innermost frame */
    uint32_t      line, col;
    const char   *function;
    size_t        depth;     /* frames on the stack (ec_debug_depth) */
    /* EC_DEBUG_ERROR */
    const char   *message;   /* NUL-terminated */
    int           code;
    int           caught;
} ec_DebugInfo;

typedef ec_DebugAction (*ec_DebugHook)(ec_State *S, const ec_DebugInfo *info, void *ud);

/* Set the hook (NULL removes it). It may be removed at any time, also by
 * the hook itself. Set from a native function while a script runs, it
 * reports the events of runs that start (or resume) afterwards: scripts run
 * without per-instruction checks unless a hook was set when they started.
 * The hook may call ec_debug_* functions,
 * ec_interrupt and ec_set_debug_hook, but must not run scripts (ec_call,
 * ec_run_main, ec_session_eval, ...): those return EC_ERR_ARG; no events are
 * reported while it runs. */
EC_API void ec_set_debug_hook(ec_State *S, ec_DebugHook hook, void *ud);

/* Inspecting a stopped run: valid inside the hook, and while a run is
 * suspended (EC_YIELD). Frame 0 is the innermost. */
typedef struct ec_FrameInfo {
    const char *function;
    const char *file;
    uint32_t    line, col;
    uint32_t    nlocals;  /* variables in scope (0 without ec_Config.debug_info) */
    uint32_t    nglobals; /* global variables of its file (likewise) */
} ec_FrameInfo;

EC_API size_t    ec_debug_depth(const ec_State *S);
/* EC_ERR_ARG if there is no such frame. */
EC_API ec_Status ec_debug_frame(const ec_State *S, size_t frame, ec_FrameInfo *out);

typedef struct ec_LocalInfo {
    const char *name;
    const char *type;    /* its type's name */
    const char *value;   /* formatted as the REPL shows values */
    size_t      value_len;
} ec_LocalInfo;

/* Variable `index` (0 .. nlocals - 1, in order of declaration; parameters
 * first) of a frame. When an inner block's variable hides an outer one of
 * the same name, both are listed: the later one is the visible one. The
 * strings are valid until the next call of ec_debug_local. EC_ERR_ARG if
 * there is no such variable, EC_ERR_MEMORY if formatting it runs out of
 * memory. */
EC_API ec_Status ec_debug_local(ec_State *S, size_t frame, uint32_t index, ec_LocalInfo *out);

/* Global variable `index` (0 .. nglobals - 1, in order of declaration) of
 * the file a frame runs in; otherwise like ec_debug_local. */
EC_API ec_Status ec_debug_global(ec_State *S, size_t frame, uint32_t index, ec_LocalInfo *out);

/* The source text of a loaded file (by its loaded name, as in
 * ec_FrameInfo.file), or NULL. Owned by S. */
EC_API const char *ec_debug_source(const ec_State *S, const char *file, size_t *len);

/* The first line of function `name` that has code, or 0 if no loaded file
 * has such a function; its file is stored in *file (may be NULL). */
EC_API uint32_t ec_debug_function_line(const ec_State *S, const char *name, const char **file);

/* The first line at or after `line` of a loaded file that has code (where a
 * breakpoint can stop), or 0 if there is none. `file` is matched against the
 * names of loaded files: exactly, or by its last path components (so
 * "lib/util.ec" and "util.ec" match "/home/me/proj/lib/util.ec"). The
 * loaded file's name is stored in *matched (may be NULL); it stays valid
 * until ec_free. */
EC_API uint32_t ec_debug_code_line(const ec_State *S, const char *file, uint32_t line,
                                   const char **matched);

#ifdef __cplusplus
}
#endif

#endif /* EASYC_H */
