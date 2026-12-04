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
};

/* Should the next allocation point collect first? EC_GC_STRESS builds collect
 * at every allocation point, to expose missing roots. */
#if defined(EC_GC_STRESS) && EC_GC_STRESS
#define EC_GC_DUE(S) ((void)(S), 1)
#else
#define EC_GC_DUE(S) ((S)->heap_bytes >= (S)->gc_next || (S)->gc_force)
#endif

#endif /* EC_API_STATE_H */
