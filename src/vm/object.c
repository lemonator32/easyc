#include "vm/object.h"

#include "api/state.h"
#include "core/ckd.h"

#include <string.h>

static void link_obj(ec_State *S, ec_Obj *o, ec_ObjKind kind) {
    o->kind = (uint8_t)kind;
    o->marked = 0;
    o->pinned = 0;
    o->next = S->objects;
    S->objects = o;
}

ec_String *ec_str_new(ec_State *S, const char *data, size_t len) {
    ec_String *s;
    if (len > EC_MAX_STRING_LEN) return NULL;
    s = (ec_String *)ec_mem_alloc(&S->alloc, sizeof *s + len);
    if (!s) return NULL;
    link_obj(S, &s->obj, OBJ_STRING);
    s->len = (uint32_t)len;
    if (len) memcpy(EC_STR_DATA(s), data, len);
    return s;
}

ec_String *ec_str_concat(ec_State *S, const ec_String *a, const ec_String *b, int *too_long) {
    size_t la = ec_str_len(a), lb = ec_str_len(b);
    ec_String *s;
    *too_long = 0;
    if (lb == 0) return (ec_String *)a;
    if (la == 0) return (ec_String *)b;
    if (la + lb > EC_MAX_STRING_LEN) {
        *too_long = 1;
        return NULL;
    }
    s = (ec_String *)ec_mem_alloc(&S->alloc, sizeof *s + la + lb);
    if (!s) return NULL;
    link_obj(S, &s->obj, OBJ_STRING);
    s->len = (uint32_t)(la + lb);
    memcpy(EC_STR_DATA(s), ec_str_data(a), la);
    memcpy(EC_STR_DATA(s) + la, ec_str_data(b), lb);
    return s;
}

int ec_str_cmp(const ec_String *a, const ec_String *b) {
    uint32_t la = ec_str_len(a), lb = ec_str_len(b);
    int c = memcmp(ec_str_data(a), ec_str_data(b), la < lb ? la : lb);
    if (c) return c < 0 ? -1 : 1;
    return la < lb ? -1 : la > lb;
}

int ec_str_eq(const ec_String *a, const ec_String *b) {
    uint32_t la = ec_str_len(a);
    return a == b || (la == ec_str_len(b) && memcmp(ec_str_data(a), ec_str_data(b), la) == 0);
}

ec_Dyn *ec_dyn_new(ec_State *S, uint32_t esz) {
    ec_Dyn *d = (ec_Dyn *)ec_mem_alloc(&S->alloc, sizeof *d);
    if (!d) return NULL;
    link_obj(S, &d->obj, OBJ_DYN);
    d->esz = esz ? esz : 1;
    d->len = 0;
    d->cap = 0;
    d->data = NULL;
    return d;
}

int ec_dyn_reserve(ec_State *S, ec_Dyn *d, uint32_t extra) {
    uint64_t need = (uint64_t)d->len + extra, ncap;
    size_t old_bytes, new_bytes;
    ec_Value *nd;
    if (need <= d->cap) return 0;
    if (need > EC_MAX_DYN_LEN) return -2;
    ncap = d->cap ? (uint64_t)d->cap * 2 : 4;
    while (ncap < need) ncap *= 2;
    if (ncap > EC_MAX_DYN_LEN) ncap = EC_MAX_DYN_LEN;
    if (ec_ckd_mul_size(&new_bytes, (size_t)ncap, (size_t)d->esz * sizeof(ec_Value))) return -1;
    old_bytes = (size_t)d->cap * d->esz * sizeof(ec_Value);
    nd = (ec_Value *)ec_mem_realloc(&S->alloc, d->data, old_bytes, new_bytes);
    if (!nd) return -1;
    d->data = nd;
    d->cap = (uint32_t)ncap;
    return 0;
}

void ec_heap_free_all(ec_State *S) {
    ec_Obj *o = S->objects;
    while (o) {
        ec_Obj *next = o->next;
        if (o->kind == OBJ_STRING) {
            ec_String *s = (ec_String *)o;
            ec_mem_free(&S->alloc, s, sizeof *s + s->len);
        } else {
            ec_Dyn *d = (ec_Dyn *)o;
            ec_mem_free(&S->alloc, d->data, (size_t)d->cap * d->esz * sizeof(ec_Value));
            ec_mem_free(&S->alloc, d, sizeof *d);
        }
        o = next;
    }
    S->objects = NULL;
}
