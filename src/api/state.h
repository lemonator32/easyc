/*
 * state.h - internal layout of ec_State.
 */
#ifndef EC_API_STATE_H
#define EC_API_STATE_H

#include "core/alloc.h"
#include "core/diag.h"
#include "compile/xsig.h"
#include "core/vec.h"
#include "easyc.h"
#include "vm/object.h"
#include "vm/vm.h"

/* A function registered with ec_register_native. */
typedef struct ec_HostFunc {
    char       *name;
    char       *sig;      /* exchange signature (compile/xsig.h) */
    ec_XType    ret;
    ec_XType   *params;
    uint32_t    nparams;
    ec_NativeFn fn;
    void       *ud;
} ec_HostFunc;

/* One scalar of a host struct: where it lives in the VM value and in the C
 * struct. `k` is its exchange letter ('b' is a 1-byte C bool). */
typedef struct ec_CField {
    uint32_t slot;
    uint32_t offset;
    char     k;
} ec_CField;

/* A type registered with ec_register_type. */
typedef struct ec_HostType {
    char         *name;
    ec_HostTypeKind   kind;
    uint32_t      nslots;   /* EC_KIND_STRUCT: VM slots */
    size_t        csize;    /* EC_KIND_STRUCT: C size */
    ec_CField    *cfields;
    uint32_t      ncfields;
    ec_FinalizeFn finalize;
    void         *ud;
} ec_HostType;

/* A block of host declarations: every script is checked as if they came
 * first (api/embed.c). */
enum { HD_DECLS, HD_TYPE, HD_NATIVE };
typedef struct ec_HostDecl {
    char   *src;
    size_t  len;
    char   *file;  /* name used in diagnostics */
    int     kind;
    int32_t index; /* HD_TYPE: host type, HD_NATIVE: host function */
} ec_HostDecl;

/* A value on the host value stack (tagged, unlike VM slots). */
typedef struct ec_HostVal {
    ec_ValueType type;
    uint32_t     tid;  /* STRUCT, POINTER, HANDLE: host type */
    int          cnst; /* POINTER: to const */
    ec_Value     v;    /* scalars; string; struct copy (ec_Dyn); pointer, handle or
                          ec_Func reference */
    int64_t      off;  /* POINTER: slot offset */
} ec_HostVal;

struct ec_Ref {
    struct ec_Ref *prev, *next;
    ec_HostVal     v;
};

/* What to do with the result of a suspended run (ec_resume). */
typedef enum ec_SuspKind { SUSP_NONE = 0, SUSP_CALL, SUSP_MAIN } ec_SuspKind;

#define EC_NATIVE_MSG_MAX 512

struct ec_State {
    ec_Alloc     alloc;
    ec_DiagList  diags;

    ec_WriteFn   out;
    ec_WriteFn   err;
    void        *io_ud;

    uint64_t     instruction_limit;
    ec_LimitMode limit_mode;

    /* Written by ec_interrupt(), possibly from a signal handler. A plain
     * volatile int keeps us off <signal.h>/<stdatomic.h>, which some targets
     * (MSVC, WASI) lack or restrict. */
    volatile int interrupted;

    /* Heap: every object, linked through ec_Obj.next, and the same objects
     * in a hash set so the collector can recognize references in untyped
     * stack slots (vm/gc.c). */
    ec_Obj      *objects;
    size_t       nobjects;
    const ec_Obj **objset;
    size_t       objset_cap;
    size_t       heap_bytes;  /* bytes held by heap objects */
    size_t       gc_next;     /* collect when heap_bytes reaches this */
    int          gc_force;    /* collect at the next allocation point (after OOM) */
    int          gc_stress;   /* ec_Config.gc_stress: collect at every allocation point */
    unsigned long gc_count;   /* collections so far */
    EC_VEC(ec_Obj *) gray;
    /* Loaded modules, owned by the state, newest first. */
    ec_Module   *modules;
    EC_VEC(ec_Module *) initq;   /* scratch for ec_vm_run */
    /* Import search paths (ec_Config.search_paths), copied. */
    char       **search_paths;
    size_t       nsearch_paths;

    /* Interpreter stacks. */
    ec_Value    *stack;
    size_t       stack_cap; /* slots */
    ec_Frame    *frames;
    size_t       nframes, frames_cap;

    /* Scratch text buffer for formatting. */
    EC_VEC(char) scratch;

    /* main(string args[]) */
    const char *const *argv;
    int          argc;

    /* Embedding (api/host.c). */
    ec_ReadFileFn read_file;
    ec_FreeFileFn free_file;
    void         *file_ud;
    EC_VEC(ec_HostFunc) hostfns;
    EC_VEC(ec_HostType) hosttypes;
    EC_VEC(ec_HostDecl) hostdecls;
    EC_VEC(ec_HostVal)  hstack;  /* value stack; its references are GC roots */
    size_t       hbase;          /* index 0 of the current frame */
    ec_Ref      *refs;           /* ec_ref_new; GC roots */
    /* Open handles by host object, so that pushing the same object twice
     * gives scripts the same pointer (weak: collected handles leave). */
    ec_Handle  **htab;
    size_t       htab_cap, htab_count;
    int          in_native;      /* native functions running (they nest via callbacks) */
    /* An uncaught error of a run started inside a native (ec_call from a
     * native): rethrown in the calling script if the native returns it. */
    int          nested_err;
    ec_Value     nested_errv[3];
    ec_Status    nested_status;  /* how the last nested run ended, if uncatchably */
    /* Instruction budget left in the current top-level run. */
    uint64_t     budget;
    /* A top-level run suspended by EC_LIMIT_YIELD. */
    ec_SuspKind  susp;
    const struct ec_Function *susp_fn; /* SUSP_CALL: the function called */
    int         *susp_exit;      /* SUSP_MAIN */
    /* ec_throw() from the running native */
    int          native_thrown;
    int          native_code;
    char         native_msg[EC_NATIVE_MSG_MAX];
    size_t       native_pushes;  /* values the running native has pushed */
    /* The uncaught error of the last run (ec_last_error); its strings live
     * in err_store (fixed size, so recording never allocates). */
    int          has_error;
    ec_ErrorInfo last_error;
    char         err_store[8192];
    /* Debugging (api/debug.c). */
    int          debug_info;     /* ec_Config.debug_info: compile local variable tables */
    ec_DebugHook debug_hook;
    void        *debug_ud;
    int          in_hook;        /* the hook is running: no events */
    int          debug_resume;   /* a run paused by the hook resumes: no event at its pc */
    size_t       debug_frame;    /* frame and pc of the last instruction seen with a hook */
    uint32_t     debug_pc;
    EC_VEC(char) debug_buf;      /* ec_debug_local's strings */
    uint64_t     hash_key[2];    /* SipHash key for map keys (vm/map.c), from ec_Config.hash_seed */
};

/* Should the next allocation point collect first? EC_GC_STRESS builds collect
 * at every allocation point, to expose missing roots. */
#if defined(EC_GC_STRESS) && EC_GC_STRESS
#define EC_GC_DUE(S) ((void)(S), 1)
#else
#define EC_GC_DUE(S) ((S)->heap_bytes >= (S)->gc_next || (S)->gc_force || (S)->gc_stress)
#endif

#endif /* EC_API_STATE_H */
