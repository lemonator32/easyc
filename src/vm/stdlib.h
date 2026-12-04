/*
 * stdlib.h - library functions implemented in C.
 *
 * The checker reads each function's name and signature from this table, the
 * compiler emits OP_NATIVE with the table index, and the VM calls `fn`.
 *
 * Signature strings are "R(PPP)", one letter per type:
 *   v void   b bool   c char   s string
 *   a int8   h int16  i int    l long
 *   y byte   t uint16 u uint   U ulong   f float   d double
 *   S string[..]              Z const string[]
 *   I int *  D double *       W StringBuilder *   w const StringBuilder *
 *   A Arena *    B Bytes    X BytesBuilder *   x const BytesBuilder *   T string *
 * Host functions (ec_register_native) and functions called from C (ec_call)
 * use the scalar letters (b c s a h i l y t u U f d, and v as a result).
 *
 * Arguments are laid out slot by slot (a pointer takes 2 slots, a slice 3).
 * Natives never trigger a collection; they may allocate. They must not
 * change visible state before an allocation that can fail, so the VM can
 * collect garbage and retry the call after running out of memory.
 */
#ifndef EC_VM_STDLIB_H
#define EC_VM_STDLIB_H

#include "vm/value.h"

#include <stddef.h>

typedef struct ec_State ec_State;

/* Return 0 on success, EC_NATIVE_ERROR after writing a message to `err`,
 * or EC_NATIVE_OOM when an allocation fails. */
#define EC_NATIVE_ERROR 1
#define EC_NATIVE_OOM   (-1)

typedef int (*ec_LibFn)(ec_State *S, const ec_Value *args, ec_Value *ret, char *err,
                           size_t errn);

typedef struct ec_NativeDesc {
    const char *name;
    const char *sig;
    ec_LibFn fn;
} ec_NativeDesc;

extern const ec_NativeDesc ec_natives[];
/* Element layout of a string array built in C (string_split, main's args). */
extern const ec_Layout     ec_layout_string;
extern const unsigned      ec_nnatives;

#endif /* EC_VM_STDLIB_H */
