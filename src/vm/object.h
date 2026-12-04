/*
 * object.h - heap objects.
 *
 * Milestone 1 has no collector yet: every object is linked into the state's
 * object list and released by ec_free(). The header already carries a mark
 * bit for the mark-sweep collector planned for milestone 2.
 */
#ifndef EC_VM_OBJECT_H
#define EC_VM_OBJECT_H

#include "vm/value.h"

#include <stddef.h>
#include <stdint.h>

typedef struct ec_State ec_State;

typedef enum ec_ObjKind { OBJ_STRING, OBJ_DYN } ec_ObjKind;

typedef struct ec_Obj {
    struct ec_Obj *next;
    uint8_t        kind;
    uint8_t        marked;
    uint8_t        pinned; /* referenced by a module's constant table */
} ec_Obj;

/* Immutable UTF-8 bytes follow the header (not NUL-terminated). */
typedef struct ec_String {
    ec_Obj   obj;
    uint32_t len;
} ec_String;

#define EC_STR_DATA(s) ((char *)((s) + 1))
#define EC_MAX_STRING_LEN 0x7FFFFFFFu

/* Growable array of `esz`-slot elements. */
typedef struct ec_Dyn {
    ec_Obj    obj;
    uint32_t  esz;
    uint32_t  len;  /* elements */
    uint32_t  cap;  /* elements */
    ec_Value *data;
} ec_Dyn;

#define EC_MAX_DYN_LEN 0x7FFFFFFFu

ec_String *ec_str_new(ec_State *S, const char *data, size_t len);
/* Concatenate; returns NULL on OOM or if the result would be too long
 * (*too_long is set in that case). */
ec_String *ec_str_concat(ec_State *S, const ec_String *a, const ec_String *b, int *too_long);
static inline uint32_t ec_str_len(const ec_String *s) {
    return s ? s->len : 0;
}
static inline const char *ec_str_data(const ec_String *s) {
    return s ? EC_STR_DATA(s) : "";
}
int ec_str_cmp(const ec_String *a, const ec_String *b);
int ec_str_eq(const ec_String *a, const ec_String *b);

ec_Dyn *ec_dyn_new(ec_State *S, uint32_t esz);
/* Ensure room for `extra` more elements. Returns 0, -1 on OOM, -2 if too long. */
int     ec_dyn_reserve(ec_State *S, ec_Dyn *d, uint32_t extra);

void ec_heap_free_all(ec_State *S);

#endif /* EC_VM_OBJECT_H */
