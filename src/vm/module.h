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

typedef struct ec_Func {
    const char *name;
    int32_t    *code;
    uint32_t    ncode;
    uint32_t   *lines;      /* source line of each code word */
    uint32_t   *cols;       /* source column of each code word */
    uint32_t    param_slots;
    uint32_t    ret_slots;
    uint32_t    frame_size; /* slots */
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

    ec_Value         *globals;
    uint32_t          nglobals;
    int               initialized;
};

#endif /* EC_VM_MODULE_H */
