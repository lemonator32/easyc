/*
 * module.h - a compiled module (the output of ec_load).
 */
#ifndef EC_VM_MODULE_H
#define EC_VM_MODULE_H

#include "core/arena.h"
#include "core/fmt.h"
#include "vm/object.h"
#include "vm/value.h"

#include <stdint.h>
#include <string.h>

/* A pc range of a function guarded by a catch block or a pending defer.
 * When an error is raised at a pc inside [start, end), the error value
 * (3 slots: message, code, trace) is stored at frame slot `slot` and
 * execution continues at `target`. The innermost (largest depth) match wins. */
typedef struct ec_Handler {
    uint32_t start, end;
    uint32_t target;
    uint32_t slot;
    uint32_t depth;
    uint32_t catches; /* a try's catch block (else a defer's landing pad: it rethrows) */
} ec_Handler;

/* A named local variable or parameter, for debuggers (only compiled when
 * the state was created with ec_Config.debug_info). It is in scope at the
 * pcs [start, end); its value is at frame slot `slot`, or, if `boxed`, in
 * the heap object (ec_Dyn) that slot refers to. `desc` describes its type
 * for vm/show.c (name, newline, layout). */
typedef struct ec_LocalVar {
    const char *name;
    const char *desc;
    uint32_t    slot;
    uint32_t    nslots;     /* frame slots it occupies (1 if boxed) */
    uint32_t    start, end;
    int         boxed;
} ec_LocalVar;

typedef struct ec_Func {
    const struct ec_Module *mod;
    const char *name;
    int32_t    *code;
    uint32_t    ncode;
    uint32_t   *lines;      /* source line of each code word */
    uint32_t   *cols;       /* source column of each code word */
    uint32_t    param_slots;
    uint32_t    ret_slots;
    uint32_t    frame_size; /* slots */
    ec_Handler *handlers;
    uint32_t    nhandlers;
    ec_LocalVar *locals;    /* in order of declaration; NULL without debug info */
    uint32_t    nlocals;
    int         is_export;
    const char *sig;        /* "R(PP..)" if every parameter and the result can be
                               exchanged with C (see vm/stdlib.h), else NULL */
    const struct ec_Function *handle; /* its parsed signature, for calls from C
                                         (api/embed.h); NULL if sig is NULL */
} ec_Func;

/* The name to show for fn in traces and debugger frames. A REPL input runs as
 * an internal function (api/session.c), which is shown as "<input>". */
static inline const char *ec_func_display_name(const ec_Func *fn) {
    return strcmp(fn->name, "__repl_run") == 0 ? "<input>" : fn->name;
}

typedef struct ec_EnumInfo {
    const char *name;
    int32_t    *values;
    uint32_t    count;
} ec_EnumInfo;

/* The byte image of a plain-data type for to_bytes and from_bytes
 * (docs/SERIALIZATION.md): its scalars, where each lives among the value's
 * slots, and its offset in the little-endian C layout. */
typedef struct ec_CImageField {
    char     k;      /* b c a h i l y t u U f d (as in stdlib.h), e (enum) */
    uint32_t slot;
    uint32_t off;
    int32_t  en;     /* e: index into the module's enums */
} ec_CImageField;

typedef struct ec_CImage {
    uint32_t        size;   /* bytes (sizeof) */
    uint32_t        nslots; /* value slots */
    uint32_t        nfields;
    ec_CImageField *fields;
} ec_CImage;

/* A map type (docs/DEFERRED_FEATURES.md): its entries' layout and how its
 * keys are compared and shown. */
typedef struct ec_MapInfo {
    uint32_t    entry_layout; /* the key's slot, then the value's slots */
    uint32_t    strkey;       /* keys are strings or Bytes, compared by content */
    const char *keydesc;      /* the key type's descriptor (vm/show.c), for messages */
} ec_MapInfo;

/* Where a module is in running its global initializers (vm/vm.c). */
enum { EC_INIT_NONE, EC_INIT_QUEUED, EC_INIT_RUNNING, EC_INIT_DONE };

/* The name of a module's initializer function: its global initializers and
 * top-level statements, in textual order. Shown in stack traces. Not a valid
 * identifier, so scripts and hosts cannot call it. */
#define EC_INIT_FUNC_NAME "<top level>"

/* The compiled form of one file (spec 9: each file is a module). */
struct ec_Module {
    struct ec_Module *next;
    ec_Arena          arena;  /* owns everything below except heap objects */
    const char       *file;   /* its canonical identifier (api/load.c) */
    char             *src;    /* its source, for checking later loads that import it */
    size_t            srclen;

    ec_Func          *funcs;
    uint32_t          nfuncs;
    /* Functions its code calls or takes the address of (OP_CALL, OP_LOADF):
     * its own funcs, in order, then those of the files it imports. */
    const ec_Func   **fref;
    uint32_t          nfref;
    struct ec_Module **gmods;     /* other files whose globals it uses (OP_LDGOBJ) */
    uint32_t          ngmods;
    struct ec_Module **deps;      /* the module of each import, in order (may be itself):
                                     initialized before it */
    uint32_t          ndeps;
    int32_t           main_index; /* -1 if there is no main */
    int32_t           init_index; /* global initializers and top-level code (EC_INIT_FUNC_NAME) */
    /* Its functions by name, for ec_call (compile/compile.h): an
     * open-addressing table of func_cap entries (a power of two), each a
     * function index + 1, or 0 if the entry is empty. */
    uint32_t         *func_table;
    uint32_t          func_cap;

    ec_String       **strings;    /* constant strings (pinned heap objects) */
    uint32_t          nstrings;
    ec_Layout        *layouts;
    uint32_t          nlayouts;
    ec_EnumInfo      *enums;
    uint32_t          nenums;
    ec_CImage        *cimages;
    uint32_t          ncimages;
    ec_MapInfo       *maps;
    uint32_t          nmaps;
    ec_Fmt           *fmts;
    uint32_t          nfmts;

    ec_Dyn           *gobj;       /* globals live in one heap object (so they can be
                                     pointed to); globals == gobj->data */
    ec_Value         *globals;
    uint32_t          nglobals;
    int32_t           globals_layout;
    ec_LocalVar      *gvars;      /* its globals (debug info, as for ec_Func.locals) */
    uint32_t          ngvars;
    uint32_t          host_slots; /* the host's globals come first (api/embed.c) */
    int               layered;    /* a REPL layer (front/ast.h) */
    int               init_state; /* EC_INIT_* */
    /* Struct member defaults (spec 3.8.1) live in its last globals; those
     * below this slot have been computed (OP_DEFSET). */
    uint32_t          def_ready;
    size_t            init_depth; /* frame depth of the run that queued its initializers */
};

#endif /* EC_VM_MODULE_H */
