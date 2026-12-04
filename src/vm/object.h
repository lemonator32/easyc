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
    OBJ_HANDLE, /* a host object (ec_push_handle): scripts hold it as `T *` */
    OBJ_ARENA   /* an arena (`Arena *`): allocates from chunks, which are OBJ_DYN */
} ec_ObjKind;

/* ec_Obj.chunk: whether an OBJ_DYN is an arena chunk (docs/ARENAS.md). */
enum { EC_CHUNK_NONE, EC_CHUNK_LIVE, EC_CHUNK_DEAD };

typedef struct ec_Obj {
    struct ec_Obj *next;
    uint8_t        kind;
    uint8_t        marked;
    uint8_t        pinned; /* referenced by a module's constant table */
    uint8_t        chunk;  /* EC_CHUNK_*: only read to word errors */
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

/* An arena (docs/ARENAS.md). Allocations are bumped into chunks: OBJ_DYN
 * objects of fixed capacity, each holding elements of one layout, so the
 * collector traces them like any array. Reset and destroy set every chunk's
 * length to 0, so the length checks of every access catch stale pointers.
 * Reset keeps the chunks' buffers as spares for new chunks. */
typedef struct ec_ArenaSpare {
    ec_Value *data;
    size_t    slots;
} ec_ArenaSpare;

typedef struct ec_ArenaCur {
    const ec_Layout *lay;  /* key: the layout allocated (never NULL) */
    ec_Dyn          *chunk;
} ec_ArenaCur;

typedef struct ec_ArenaObj {
    ec_Obj         obj;
    uint32_t       destroyed;
    uint32_t       chunk_slots; /* buffer size of an ordinary chunk */
    ec_Dyn       **chunks;      /* every chunk since the last reset (traced) */
    uint32_t       nchunks, chunks_cap;
    ec_ArenaCur   *cur;         /* the chunk being filled, per layout */
    uint32_t       ncur, cur_cap;
    ec_ArenaSpare *spares;      /* buffers kept by the last reset */
    uint32_t       nspares, spares_cap;
} ec_ArenaObj;

#define EC_ARENA_DEFAULT_BYTES 4096

/* A new arena whose chunks hold `chunk_bytes` (rounded up to whole slots).
 * NULL on out of memory. */
ec_ArenaObj *ec_arena_obj_new(ec_State *S, size_t chunk_bytes);
/* Allocate n zero-bit elements of layout L (callers apply zero values).
 * Returns the chunk and stores the slot offset in *off; NULL on out of
 * memory, or if n elements are too many (*too_big is set then). Nothing
 * visible changes when it fails. */
ec_Dyn      *ec_arena_obj_alloc(ec_State *S, ec_ArenaObj *a, const ec_Layout *L, uint64_t n,
                                int64_t *off, int *too_big);
/* Invalidate every allocation. Reset keeps the buffers for reuse, destroy
 * frees them and marks the arena destroyed. Neither allocates. */
void         ec_arena_obj_reset(ec_State *S, ec_ArenaObj *a);
void         ec_arena_obj_destroy(ec_State *S, ec_ArenaObj *a);

/* The error for an access through a pointer or slice into a dead chunk. */
#define EC_ARENA_GONE "arena memory was used after arena_reset or arena_destroy"

/* The open handle of type `tid` to `ptr`, created if there is none. NULL on
 * out of memory. */
ec_Handle *ec_handle_get(ec_State *S, uint32_t tid, void *ptr);
/* Forget a handle that is being closed or freed. */
void       ec_handle_forget(ec_State *S, ec_Handle *h);

/* A new string of len bytes copied from data; with NULL data the caller fills
 * them in before anything else sees the string. */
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
