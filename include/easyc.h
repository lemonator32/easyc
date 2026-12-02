/*
 * easyc.h - public C API for the EasyC interpreter.
 *
 * This is the only installed header. Everything else under src/ is internal.
 *
 * Status: milestone 0 skeleton. The ABI is NOT frozen until v0.x (milestone 9);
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
    ec_WriteFn   out;               /* std::print output; NULL = discard */
    ec_WriteFn   err;               /* error traces; NULL = discard */
    void        *io_ud;             /* passed to out and err */
    /* New fields are appended here (loader, search paths, ...). */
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
 * are in ec_diagnostics(). */
EC_API ec_Status ec_load(ec_State *S, const char *name, const char *src, size_t len,
                         ec_Module **out);

#define EC_CHECK_DUMP_AST 0x1u /* write the syntax tree to the `out` sink */
#define EC_CHECK_NO_SPANS 0x2u /* omit source positions from the dump */

/* Run the load-time checks on src without producing a module (currently:
 * lexing and parsing). Returns EC_OK when there are no errors, EC_ERR_LOAD
 * with details in ec_diagnostics(), or EC_INCOMPLETE when parsing failed
 * because the input ended early (an unclosed bracket or block comment, a
 * missing ';'); a REPL can then ask for more lines. Diagnostics are recorded
 * in every case. */
EC_API ec_Status ec_check(ec_State *S, const char *name, const char *src, size_t len,
                          unsigned flags);

/* Run the module's `fn int main()`; its return value is stored in *exit_code. */
EC_API ec_Status ec_run_main(ec_State *S, ec_Module *m, int *exit_code);

#ifdef __cplusplus
}
#endif

#endif /* EASYC_H */
