/*
 * state.h - internal layout of ec_State.
 */
#ifndef EC_API_STATE_H
#define EC_API_STATE_H

#include "core/alloc.h"
#include "core/diag.h"
#include "core/vec.h"
#include "easyc.h"
#include "vm/object.h"
#include "vm/vm.h"

/* A function registered with ec_register_native. */
typedef struct ec_HostFunc {
    char       *name;
    char       *sig;  /* "R(PP..)", letters as in vm/stdlib.h */
    ec_NativeFn fn;
    void       *ud;
} ec_HostFunc;

/* A value on the host value stack (tagged, unlike VM slots). */
typedef struct ec_HostVal {
    ec_ValueType type;
    ec_Value     v;
} ec_HostVal;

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
    unsigned long gc_count;   /* collections so far */
    EC_VEC(ec_Obj *) gray;
    /* Loaded modules, owned by the state. */
    ec_Module   *modules;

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
    EC_VEC(ec_HostVal)  hstack;  /* value stack; its strings are GC roots */
    size_t       hbase;          /* index 0 of the current frame */
    int          in_native;      /* a native function is running */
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
};

/* Should the next allocation point collect first? EC_GC_STRESS builds collect
 * at every allocation point, to expose missing roots. */
#if defined(EC_GC_STRESS) && EC_GC_STRESS
#define EC_GC_DUE(S) ((void)(S), 1)
#else
#define EC_GC_DUE(S) ((S)->heap_bytes >= (S)->gc_next || (S)->gc_force)
#endif

#endif /* EC_API_STATE_H */
