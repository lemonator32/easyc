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

/* A pc range of a function guarded by a catch block or a pending defer.
 * When an error is raised at a pc inside [start, end), the error value
 * (3 slots: message, code, trace) is stored at frame slot `slot` and
 * execution continues at `target`. The innermost (largest depth) match wins. */
typedef struct ec_Handler {
    uint32_t start, end;
    uint32_t target;
    uint32_t slot;
    uint32_t depth;
} ec_Handler;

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
    int         is_export;
    const char *sig;        /* "R(PP..)" if every parameter and the result can be
                               exchanged with C (see vm/stdlib.h), else NULL */
} ec_Func;

typedef struct ec_EnumInfo {
    const char *name;
    int32_t    *values;
    uint32_t    count;
} ec_EnumInfo;

struct ec_Module {
    struct ec_Module *next;
    ec_Arena          arena;  /* owns everything below except heap objects */
    const char       *file;

    ec_Func          *funcs;
    uint32_t          nfuncs;
    int32_t           main_index; /* -1 if there is no main */
    int32_t           init_index; /* global initializers */

    ec_String       **strings;    /* constant strings (pinned heap objects) */
    uint32_t          nstrings;
    ec_Layout        *layouts;
    uint32_t          nlayouts;
    ec_EnumInfo      *enums;
    uint32_t          nenums;
    ec_Fmt           *fmts;
    uint32_t          nfmts;

    ec_Dyn           *gobj;       /* globals live in one heap object (so they can be
                                     pointed to); globals == gobj->data */
    ec_Value         *globals;
    uint32_t          nglobals;
    int32_t           globals_layout;
    int               initialized;
};

#endif /* EC_VM_MODULE_H */
