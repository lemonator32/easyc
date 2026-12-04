#include "vm/object.h"

#include "api/state.h"
#include "core/ckd.h"

#include <string.h>

static size_t obj_size(const ec_Obj *o) {
    switch (o->kind) {
    case OBJ_STRING: return sizeof(ec_String) + ((const ec_String *)o)->len + 1;
    case OBJ_DYN: return sizeof(ec_Dyn);
    case OBJ_HANDLE: return sizeof(ec_Handle);
    default: return sizeof(ec_Buf);
    }
}

/* Register a new object, or free it if it cannot be tracked. */
static void *track(ec_State *S, ec_Obj *o, ec_ObjKind kind, size_t bytes) {
    if (ec_gc_track(S, o, kind) != 0) {
        ec_mem_free(&S->alloc, o, bytes);
        return NULL;
    }
    ec_gc_account(S, (long long)bytes);
    return o;
}

ec_String *ec_str_new(ec_State *S, const char *data, size_t len) {
    ec_String *s;
    if (len > EC_MAX_STRING_LEN) return NULL;
    s = (ec_String *)ec_mem_alloc(&S->alloc, sizeof *s + len + 1);
    if (!s) return NULL;
    s->len = (uint32_t)len;
    if (len) memcpy(EC_STR_DATA(s), data, len);
    EC_STR_DATA(s)[len] = '\0'; /* hosts may read the text as a C string */
    return (ec_String *)track(S, &s->obj, OBJ_STRING, sizeof *s + len + 1);
}

/* ---- handles ------------------------------------------------------------------ */

static size_t hash_handle(const void *p) {
    uint64_t x = (uint64_t)(uintptr_t)p;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    return (size_t)x;
}

static void htab_insert(ec_Handle **tab, size_t cap, ec_Handle *h) {
    size_t i = hash_handle(h->ptr) & (cap - 1);
    while (tab[i]) i = (i + 1) & (cap - 1);
    tab[i] = h;
}

ec_Handle *ec_handle_get(ec_State *S, uint32_t tid, void *ptr) {
    ec_Handle *h;
    size_t i;
    if (S->htab_cap) {
        for (i = hash_handle(ptr) & (S->htab_cap - 1); S->htab[i];
             i = (i + 1) & (S->htab_cap - 1)) {
            h = S->htab[i];
            if (h->ptr == ptr && h->tid == tid) return h;
        }
    }
    if ((S->htab_count + 1) * 2 > S->htab_cap) {
        size_t ncap = S->htab_cap ? S->htab_cap * 2 : 64;
        ec_Handle **nt = (ec_Handle **)ec_mem_alloc_array(&S->alloc, ncap, sizeof *nt);
        if (!nt) return NULL;
        memset((void *)nt, 0, ncap * sizeof *nt);
        for (i = 0; i < S->htab_cap; i++)
            if (S->htab[i]) htab_insert(nt, ncap, S->htab[i]);
        ec_mem_free(&S->alloc, (void *)S->htab, S->htab_cap * sizeof *S->htab);
        S->htab = nt;
        S->htab_cap = ncap;
    }
    h = (ec_Handle *)ec_mem_alloc(&S->alloc, sizeof *h);
    if (!h) return NULL;
    h->tid = tid;
    h->closed = 0;
    h->ptr = ptr;
    if (!track(S, &h->obj, OBJ_HANDLE, sizeof *h)) return NULL;
    htab_insert(S->htab, S->htab_cap, h);
    S->htab_count++;
    return h;
}

void ec_handle_forget(ec_State *S, ec_Handle *h) {
    size_t mask, i, j;
    if (!S->htab_cap) return;
    mask = S->htab_cap - 1;
    for (i = hash_handle(h->ptr) & mask; S->htab[i] != h; i = (i + 1) & mask)
        if (!S->htab[i]) return; /* not in the table */
    /* Delete with backward shifting, keeping every probe chain intact. */
    S->htab[i] = NULL;
    S->htab_count--;
    for (j = (i + 1) & mask; S->htab[j]; j = (j + 1) & mask) {
        size_t k = hash_handle(S->htab[j]->ptr) & mask;
        int move = i <= j ? (k <= i || k > j) : (k <= i && k > j);
        if (move) {
            S->htab[i] = S->htab[j];
            S->htab[j] = NULL;
            i = j;
        }
    }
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
    s = (ec_String *)ec_mem_alloc(&S->alloc, sizeof *s + la + lb + 1);
    if (!s) return NULL;
    s->len = (uint32_t)(la + lb);
    memcpy(EC_STR_DATA(s), ec_str_data(a), la);
    memcpy(EC_STR_DATA(s) + la, ec_str_data(b), lb);
    EC_STR_DATA(s)[la + lb] = '\0';
    return (ec_String *)track(S, &s->obj, OBJ_STRING, sizeof *s + la + lb + 1);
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

ec_Dyn *ec_dyn_new(ec_State *S, uint32_t esz, const ec_Layout *lay) {
    ec_Dyn *d = (ec_Dyn *)ec_mem_alloc(&S->alloc, sizeof *d);
    if (!d) return NULL;
    d->esz = esz ? esz : 1;
    d->len = 0;
    d->cap = 0;
    d->lay = lay && lay->has_refs ? lay : NULL;
    d->data = NULL;
    return (ec_Dyn *)track(S, &d->obj, OBJ_DYN, sizeof *d);
}

ec_Dyn *ec_dyn_new_len(ec_State *S, uint32_t esz, const ec_Layout *lay, uint64_t len,
                       int *too_big) {
    ec_Dyn *d;
    size_t bytes;
    *too_big = 0;
    if (esz == 0) esz = 1;
    if (len > EC_MAX_DYN_LEN || ec_ckd_mul_size(&bytes, (size_t)len, (size_t)esz * sizeof(ec_Value))) {
        *too_big = 1;
        return NULL;
    }
    d = (ec_Dyn *)ec_mem_alloc(&S->alloc, sizeof *d);
    if (!d) return NULL;
    d->esz = esz;
    d->len = (uint32_t)len;
    d->cap = (uint32_t)len;
    d->lay = lay && lay->has_refs ? lay : NULL;
    d->data = NULL;
    if (bytes) {
        d->data = (ec_Value *)ec_mem_alloc(&S->alloc, bytes);
        if (!d->data) {
            ec_mem_free(&S->alloc, d, sizeof *d);
            return NULL;
        }
        memset(d->data, 0, bytes);
    }
    {
        ec_Value *data = d->data; /* track() frees d when it fails */
        if (!track(S, &d->obj, OBJ_DYN, sizeof *d)) {
            ec_mem_free(&S->alloc, data, bytes);
            return NULL;
        }
    }
    ec_gc_account(S, (long long)bytes);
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
    ec_gc_account(S, (long long)(new_bytes - old_bytes));
    return 0;
}

ec_Buf *ec_buf_new(ec_State *S) {
    ec_Buf *b = (ec_Buf *)ec_mem_alloc(&S->alloc, sizeof *b);
    if (!b) return NULL;
    b->len = b->cap = 0;
    b->data = NULL;
    return (ec_Buf *)track(S, &b->obj, OBJ_BUF, sizeof *b);
}

int ec_buf_reserve(ec_State *S, ec_Buf *b, size_t extra) {
    size_t need = (size_t)b->len + extra, ncap;
    char *nd;
    if (need <= b->cap) return 0;
    if (extra > EC_MAX_STRING_LEN || need > EC_MAX_STRING_LEN) return -2;
    ncap = b->cap ? (size_t)b->cap * 2 : 32;
    while (ncap < need) ncap *= 2;
    if (ncap > EC_MAX_STRING_LEN) ncap = EC_MAX_STRING_LEN;
    nd = (char *)ec_mem_realloc(&S->alloc, b->data, b->cap, ncap);
    if (!nd) return -1;
    ec_gc_account(S, (long long)(ncap - b->cap));
    b->data = nd;
    b->cap = (uint32_t)ncap;
    return 0;
}

/* Free one object and everything it owns (used by the sweeper too). */
void ec_obj_free(ec_State *S, ec_Obj *o);
void ec_obj_free(ec_State *S, ec_Obj *o) {
    size_t extra = 0;
    if (o->kind == OBJ_DYN) {
        ec_Dyn *d = (ec_Dyn *)o;
        extra = (size_t)d->cap * d->esz * sizeof(ec_Value);
        ec_mem_free(&S->alloc, d->data, extra);
    } else if (o->kind == OBJ_BUF) {
        ec_Buf *b = (ec_Buf *)o;
        extra = b->cap;
        ec_mem_free(&S->alloc, b->data, extra);
    } else if (o->kind == OBJ_HANDLE) {
        /* An unclosed resource: let the host clean it up. */
        ec_Handle *h = (ec_Handle *)o;
        if (!h->closed) ec_handle_forget(S, h);
        if (!h->closed && h->tid < S->hosttypes.count) {
            const ec_HostType *ht = &S->hosttypes.items[h->tid];
            if (ht->finalize) ht->finalize(ht->ud, h->ptr);
        }
    }
    ec_gc_account(S, -(long long)(obj_size(o) + extra));
    ec_mem_free(&S->alloc, o, obj_size(o));
}
