/*
 * object.h - heap objects.
 *
 * Every object is linked into the state's object list and registered in its
 * object set (vm/gc.c). The collector is a non-moving, precise-heap
 * mark-and-sweep collector (plan 4.1); see gc.c for how roots are found.
 */
#ifndef EC_VM_OBJECT_H
#define EC_VM_OBJECT_H

#include "vm/value.h"

#include <stddef.h>
#include <stdint.h>

typedef struct ec_State ec_State;

typedef enum ec_ObjKind {
    OBJ_STRING, /* immutable text */
    OBJ_DYN,    /* array of value slots: dynamic arrays, boxes, `new`, globals */
    OBJ_BUF,    /* growable byte buffer (StringBuilder) */
    OBJ_HANDLE  /* a host object (ec_push_handle): scripts hold it as `T *` */
} ec_ObjKind;

typedef struct ec_Obj {
    struct ec_Obj *next;
    uint8_t        kind;
    uint8_t        marked;
    uint8_t        pinned; /* referenced by a module's constant table */
} ec_Obj;

/* Immutable UTF-8 bytes follow the header, followed by a NUL byte so hosts
 * can read the text as a C string (the text itself may contain NULs). */
typedef struct ec_String {
    ec_Obj   obj;
    uint32_t len;
} ec_String;

#define EC_STR_DATA(s) ((char *)((s) + 1))
#define EC_MAX_STRING_LEN 0x7FFFFFFFu

/* Array of `len` elements of `esz` slots each. Dynamic arrays grow; boxes
 * (address-taken locals, `new T`) have len 1; `new T[n]` buffers have len n.
 * `lay` describes one element for the collector (NULL: no references). */
typedef struct ec_Dyn {
    ec_Obj           obj;
    uint32_t         esz;
    uint32_t         len;  /* elements */
    uint32_t         cap;  /* elements */
    const ec_Layout *lay;
    ec_Value        *data;
} ec_Dyn;

#define EC_MAX_DYN_LEN 0x7FFFFFFFu

typedef struct ec_Buf {
    ec_Obj   obj;
    uint32_t len, cap;
    char    *data;
} ec_Buf;

/* A handle of host type `tid` (api/state.h) to the host's object `ptr`.
 * Closing a resource marks it closed; an open resource is finalized when it
 * is collected. */
typedef struct ec_Handle {
    ec_Obj   obj;
    uint32_t tid;
    uint32_t closed;
    void    *ptr;
} ec_Handle;

/* The open handle of type `tid` to `ptr`, created if there is none. NULL on
 * out of memory. */
ec_Handle *ec_handle_get(ec_State *S, uint32_t tid, void *ptr);
/* Forget a handle that is being closed or freed. */
void       ec_handle_forget(ec_State *S, ec_Handle *h);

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

/* An empty growable array. */
ec_Dyn *ec_dyn_new(ec_State *S, uint32_t esz, const ec_Layout *lay);
/* An array of `len` zero-bit elements (callers apply zero values). Returns
 * NULL on OOM or if len * esz is too large (*too_big is set then). */
ec_Dyn *ec_dyn_new_len(ec_State *S, uint32_t esz, const ec_Layout *lay, uint64_t len,
                       int *too_big);
/* Ensure room for `extra` more elements. Returns 0, -1 on OOM, -2 if too long. */
int     ec_dyn_reserve(ec_State *S, ec_Dyn *d, uint32_t extra);

ec_Buf *ec_buf_new(ec_State *S);
/* Ensure room for `extra` more bytes. Returns 0, -1 on OOM, -2 if too long. */
int     ec_buf_reserve(ec_State *S, ec_Buf *b, size_t extra);

/* ---- collector (vm/gc.c) ---- */

/* Register a freshly allocated object. Returns 0, or -1 on OOM (the caller
 * frees the object). */
int  ec_gc_track(ec_State *S, ec_Obj *o, ec_ObjKind kind);
/* Account for `n` more (or, negative, fewer) heap bytes. */
void ec_gc_account(ec_State *S, long long n);
/* Collect garbage now. Only safe between instructions (vm.c). */
void ec_gc_collect(ec_State *S);
void ec_heap_free_all(ec_State *S);

#endif /* EC_VM_OBJECT_H */
