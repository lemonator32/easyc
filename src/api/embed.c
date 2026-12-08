/*
 * embed.c - the embedding API: the value stack, host declarations (types,
 * constants, native functions), calling script functions from C, references,
 * suspended runs, loading files and error reporting.
 *
 * Host declarations are kept as EasyC source blocks (S->hostdecls). Every
 * module, and every new host declaration, is checked with these blocks
 * parsed in front of it, so host types, constants and native prototypes are
 * ordinary declarations to the checker and compiler.
 */
#include "api/embed.h"

#include "compile/compile.h"
#include "core/arena.h"
#include "front/intern.h"
#include "front/parser.h"
#include "sema/check.h"
#include "vm/module.h"
#include "vm/stdlib.h"
#include "vm/vm.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define PROTO_FILE "<native prototype>"
#define DECLS_FILE "<host declarations>"

/* ---- type names and slot counts ---------------------------------------------- */

const char *ec_letter_type_name(char letter) {
    switch (letter) {
    case 'v': return "void";
    case 'b': return "bool";
    case 'c': return "char";
    case 's': return "string";
    case 'B': return "Bytes";
    case 'a': return "int8";
    case 'h': return "int16";
    case 'i': return "int";
    case 'l': return "long";
    case 'y': return "byte";
    case 't': return "uint16";
    case 'u': return "uint";
    case 'U': return "ulong";
    case 'f': return "float";
    case 'd': return "double";
    default: return "?";
    }
}

static const char *host_type_name(const ec_State *S, uint32_t tid) {
    return tid < S->hosttypes.count ? S->hosttypes.items[tid].name : "?";
}

void ec_xtype_name(const ec_State *S, const ec_XType *xt, char *buf, size_t n) {
    switch (xt->k) {
    case 'T': snprintf(buf, n, "%s", host_type_name(S, xt->tid)); return;
    case 'P': case 'H': snprintf(buf, n, "%s *", host_type_name(S, xt->tid)); return;
    case 'Q': snprintf(buf, n, "const %s *", host_type_name(S, xt->tid)); return;
    case 'F': snprintf(buf, n, "function pointer"); return;
    default: snprintf(buf, n, "%s", ec_letter_type_name(xt->k)); return;
    }
}

uint32_t ec_xtype_slots(const ec_State *S, const ec_XType *xt) {
    switch (xt->k) {
    case 'v': return 0;
    case 'T': return xt->tid < S->hosttypes.count ? S->hosttypes.items[xt->tid].nslots : 0;
    case 'P': case 'Q': case 'H': return 2;
    default: return 1;
    }
}

/* What a host value is, for error messages ("a string", "a Vec2", ...). */
static void describe(const ec_State *S, const ec_HostVal *hv, char *buf, size_t n) {
    switch (hv->type) {
    case EC_TYPE_BOOL: snprintf(buf, n, "a bool"); return;
    case EC_TYPE_INT: snprintf(buf, n, "an integer"); return;
    case EC_TYPE_DOUBLE: snprintf(buf, n, "a double"); return;
    case EC_TYPE_STRING: snprintf(buf, n, "a string"); return;
    case EC_TYPE_BYTES: snprintf(buf, n, "Bytes"); return;
    case EC_TYPE_STRUCT: snprintf(buf, n, "a %s", host_type_name(S, hv->tid)); return;
    case EC_TYPE_POINTER:
        snprintf(buf, n, "a %s%s *", hv->cnst ? "const " : "", host_type_name(S, hv->tid));
        return;
    case EC_TYPE_HANDLE: snprintf(buf, n, "a %s *", host_type_name(S, hv->tid)); return;
    case EC_TYPE_FUNCTION: snprintf(buf, n, "a function of another type"); return;
    default: snprintf(buf, n, "no value"); return;
    }
}

/* ---- conversions between host values and VM slots -------------------------- */

/* Range of the integer type with signature letter c. */
static int int_range(char c, int64_t *lo, int64_t *hi) {
    switch (c) {
    case 'a': *lo = INT8_MIN; *hi = INT8_MAX; return 1;
    case 'h': *lo = INT16_MIN; *hi = INT16_MAX; return 1;
    case 'i': *lo = INT32_MIN; *hi = INT32_MAX; return 1;
    case 'l': *lo = INT64_MIN; *hi = INT64_MAX; return 1;
    case 'y': *lo = 0; *hi = UINT8_MAX; return 1;
    case 't': *lo = 0; *hi = UINT16_MAX; return 1;
    case 'u': *lo = 0; *hi = UINT32_MAX; return 1;
    case 'c': *lo = 0; *hi = 0x10FFFF; return 1;
    default: return 0;
    }
}

static int same_fsig(const ec_Func *f, const ec_XType *xt) {
    return f->sig && strlen(f->sig) == xt->fsig_len && memcmp(f->sig, xt->fsig, xt->fsig_len) == 0;
}

int ec_host_to_slots(const ec_State *S, const ec_HostVal *hv, const ec_XType *xt, ec_Value *out,
                     char *why, size_t whyn) {
    out[0].u = 0;
    switch (xt->k) {
    case 'b':
        if (hv->type != EC_TYPE_BOOL) break;
        out->u = hv->v.u != 0;
        return 0;
    case 's':
        if (hv->type != EC_TYPE_STRING) break;
        out->ref = hv->v.ref;
        return 0;
    case 'B':
        if (hv->type != EC_TYPE_BYTES) break;
        out->ref = hv->v.ref;
        return 0;
    case 'f':
        if (hv->type == EC_TYPE_DOUBLE) out->f32 = (float)hv->v.f64;
        else if (hv->type == EC_TYPE_INT) out->f32 = (float)hv->v.i;
        else break;
        return 0;
    case 'd':
        if (hv->type == EC_TYPE_DOUBLE) out->f64 = hv->v.f64;
        else if (hv->type == EC_TYPE_INT) out->f64 = (double)hv->v.i;
        else break;
        return 0;
    case 'U':
        if (hv->type != EC_TYPE_INT) break;
        out->u = hv->v.u; /* its bit pattern */
        return 0;
    case 'T': {
        const ec_Dyn *d = (const ec_Dyn *)hv->v.ref;
        uint32_t n = ec_xtype_slots(S, xt);
        if (hv->type != EC_TYPE_STRUCT || hv->tid != xt->tid || !d) break;
        if (n) memcpy(out, d->data, n * sizeof *out);
        return 0;
    }
    case 'P': case 'Q':
        if (hv->type != EC_TYPE_POINTER || hv->tid != xt->tid || (xt->k == 'P' && hv->cnst))
            break;
        out[0].ref = hv->v.ref;
        out[1].i = hv->v.ref ? hv->off : 0;
        return 0;
    case 'H':
        if (hv->type != EC_TYPE_HANDLE || hv->tid != xt->tid) break;
        out[0].ref = hv->v.ref;
        out[1].i = 0;
        return 0;
    case 'F':
        if (hv->type != EC_TYPE_FUNCTION ||
            (hv->v.ref && !same_fsig((const ec_Func *)hv->v.ref, xt)))
            break;
        out->ref = hv->v.ref;
        return 0;
    default: {
        int64_t lo, hi;
        if (hv->type != EC_TYPE_INT || !int_range(xt->k, &lo, &hi)) break;
        if (hv->v.i < lo || hv->v.i > hi) {
            snprintf(why, whyn, "%lld", (long long)hv->v.i);
            return -2;
        }
        out->i = hv->v.i;
        return 0;
    }
    }
    describe(S, hv, why, whyn);
    return -1;
}

int ec_slots_to_host(ec_State *S, const ec_XType *xt, const ec_Value *in, ec_HostVal *out) {
    memset(out, 0, sizeof *out);
    switch (xt->k) {
    case 'b': out->type = EC_TYPE_BOOL; out->v.u = in->u != 0; return 0;
    case 's': out->type = EC_TYPE_STRING; out->v.ref = in->ref; return 0;
    case 'B': out->type = EC_TYPE_BYTES; out->v.ref = in->ref; return 0;
    case 'f': out->type = EC_TYPE_DOUBLE; out->v.f64 = (double)in->f32; return 0;
    case 'd': out->type = EC_TYPE_DOUBLE; out->v.f64 = in->f64; return 0;
    case 'T': {
        /* A copy: the host sees a value the script cannot change. */
        uint32_t n = ec_xtype_slots(S, xt);
        int too_big = 0;
        ec_Dyn *d = ec_dyn_new_len(S, n, NULL, 1, &too_big);
        if (!d) return -1;
        if (n) memcpy(d->data, in, n * sizeof *in);
        out->type = EC_TYPE_STRUCT;
        out->tid = xt->tid;
        out->v.ref = d;
        return 0;
    }
    case 'P': case 'Q':
        out->type = EC_TYPE_POINTER;
        out->tid = xt->tid;
        out->cnst = xt->k == 'Q';
        out->v.ref = in[0].ref;
        out->off = in[1].i;
        return 0;
    case 'H':
        out->type = EC_TYPE_HANDLE;
        out->tid = xt->tid;
        out->v.ref = in[0].ref;
        return 0;
    case 'F': out->type = EC_TYPE_FUNCTION; out->v.ref = in->ref; return 0;
    default: out->type = EC_TYPE_INT; out->v = *in; return 0; /* a normalized integer */
    }
}

/* ---- the value stack -------------------------------------------------------- */

static ec_HostVal *slot_at(const ec_State *S, int index) {
    size_t i;
    if (!S) return NULL;
    if (index >= 0) {
        i = S->hbase + (size_t)index;
        if (i >= S->hstack.count) return NULL;
    } else {
        size_t back = (size_t)(-(int64_t)index);
        if (back > S->hstack.count - S->hbase) return NULL;
        i = S->hstack.count - back;
    }
    return &S->hstack.items[i];
}

int ec_get_top(const ec_State *S) {
    return S ? (int)(S->hstack.count - S->hbase) : 0;
}

void ec_pop(ec_State *S, int n) {
    size_t have;
    if (!S || n <= 0) return;
    have = S->hstack.count - S->hbase;
    S->hstack.count -= (size_t)n < have ? (size_t)n : have;
}

/* Make room for one more value (before allocating the object it refers
 * to, so that object is never left unreachable). */
static ec_Status reserve1(ec_State *S) {
    int err = 0;
    EC_VEC_RESERVE(&S->alloc, &S->hstack, S->hstack.count + 1, &err);
    return err ? EC_ERR_MEMORY : EC_OK;
}

static ec_Status push_hv(ec_State *S, const ec_HostVal *hv) {
    if (reserve1(S) != EC_OK) return EC_ERR_MEMORY;
    S->hstack.items[S->hstack.count++] = *hv;
    S->native_pushes++;
    return EC_OK;
}

static ec_Status push(ec_State *S, ec_ValueType t, ec_Value v) {
    ec_HostVal hv;
    if (!S) return EC_ERR_ARG;
    memset(&hv, 0, sizeof hv);
    hv.type = t;
    hv.v = v;
    return push_hv(S, &hv);
}

ec_Status ec_push_bool(ec_State *S, int b) {
    ec_Value v;
    v.u = b != 0;
    return push(S, EC_TYPE_BOOL, v);
}

ec_Status ec_push_int(ec_State *S, int64_t x) {
    ec_Value v;
    v.i = x;
    return push(S, EC_TYPE_INT, v);
}

ec_Status ec_push_double(ec_State *S, double d) {
    ec_Value v;
    v.f64 = d;
    return push(S, EC_TYPE_DOUBLE, v);
}

ec_Status ec_push_string(ec_State *S, const char *s, size_t len) {
    ec_Value v;
    if (!S || (!s && len)) return EC_ERR_ARG;
    if (len > EC_MAX_STRING_LEN) return EC_ERR_ARG;
    if (reserve1(S) != EC_OK) return EC_ERR_MEMORY;
    v.ref = NULL; /* "" */
    if (len) {
        v.ref = ec_str_new(S, s, len);
        if (!v.ref) return EC_ERR_MEMORY;
    }
    return push(S, EC_TYPE_STRING, v);
}

ec_Status ec_push_cstring(ec_State *S, const char *s) {
    return ec_push_string(S, s, s ? strlen(s) : 0);
}

int ec_is_null(const ec_State *S, int index) {
    const ec_HostVal *hv = slot_at(S, index);
    if (!hv) return 0;
    switch (hv->type) {
    case EC_TYPE_POINTER: case EC_TYPE_HANDLE: case EC_TYPE_FUNCTION: return hv->v.ref == NULL;
    default: return 0;
    }
}

ec_Status ec_push_value(ec_State *S, int index) {
    ec_HostVal hv, *p = slot_at(S, index);
    if (!p) return EC_ERR_ARG;
    hv = *p; /* copy first: pushing may move the stack */
    return push_hv(S, &hv);
}

ec_ValueType ec_type_of(const ec_State *S, int index) {
    const ec_HostVal *hv = slot_at(S, index);
    return hv ? hv->type : EC_TYPE_NONE;
}

int ec_to_bool(const ec_State *S, int index) {
    const ec_HostVal *hv = slot_at(S, index);
    return hv && hv->type == EC_TYPE_BOOL && hv->v.u != 0;
}

int64_t ec_to_int(const ec_State *S, int index) {
    const ec_HostVal *hv = slot_at(S, index);
    return hv && hv->type == EC_TYPE_INT ? hv->v.i : 0;
}

double ec_to_double(const ec_State *S, int index) {
    const ec_HostVal *hv = slot_at(S, index);
    if (!hv) return 0.0;
    if (hv->type == EC_TYPE_DOUBLE) return hv->v.f64;
    if (hv->type == EC_TYPE_INT) return (double)hv->v.i;
    return 0.0;
}

ec_Status ec_push_bytes(ec_State *S, const void *data, size_t len) {
    ec_Value v;
    if (!S || (!data && len)) return EC_ERR_ARG;
    if (len > EC_MAX_STRING_LEN) return EC_ERR_ARG;
    if (reserve1(S) != EC_OK) return EC_ERR_MEMORY;
    v.ref = NULL; /* empty */
    if (len) {
        v.ref = ec_str_new(S, (const char *)data, len);
        if (!v.ref) return EC_ERR_MEMORY;
    }
    return push(S, EC_TYPE_BYTES, v);
}

const void *ec_to_bytes(const ec_State *S, int index, size_t *len) {
    const ec_HostVal *hv = slot_at(S, index);
    const ec_String *s = hv && hv->type == EC_TYPE_BYTES ? (const ec_String *)hv->v.ref : NULL;
    if (len) *len = ec_str_len(s);
    return ec_str_data(s);
}

const char *ec_to_string(const ec_State *S, int index, size_t *len) {
    const ec_HostVal *hv = slot_at(S, index);
    const ec_String *s = hv && hv->type == EC_TYPE_STRING ? (const ec_String *)hv->v.ref : NULL;
    if (len) *len = ec_str_len(s);
    return ec_str_data(s);
}

/* ---- references ---------------------------------------------------------------- */

ec_Ref *ec_ref_new(ec_State *S, int index) {
    const ec_HostVal *hv = slot_at(S, index);
    ec_Ref *r;
    if (!hv) return NULL;
    r = (ec_Ref *)ec_mem_alloc(&S->alloc, sizeof *r);
    if (!r) return NULL;
    r->v = *hv;
    r->prev = NULL;
    r->next = S->refs;
    if (S->refs) S->refs->prev = r;
    S->refs = r;
    return r;
}

ec_Status ec_push_ref(ec_State *S, const ec_Ref *ref) {
    if (!S || !ref) return EC_ERR_ARG;
    return push_hv(S, &ref->v);
}

void ec_ref_release(ec_State *S, ec_Ref *ref) {
    if (!S || !ref) return;
    if (ref->prev) ref->prev->next = ref->next;
    else S->refs = ref->next;
    if (ref->next) ref->next->prev = ref->prev;
    ec_mem_free(&S->alloc, ref, sizeof *ref);
}

/* ---- host types: structs and handles ----------------------------------------------- */

static int find_type(const ec_State *S, const char *name, uint32_t *tid) {
    size_t i;
    if (!name) return 0;
    for (i = 0; i < S->hosttypes.count; i++) {
        if (strcmp(S->hosttypes.items[i].name, name) == 0) {
            *tid = (uint32_t)i;
            return 1;
        }
    }
    return 0;
}

static int find_kind(const ec_State *S, const char *name, int want_struct, uint32_t *tid) {
    if (!find_type(S, name, tid)) return 0;
    return (S->hosttypes.items[*tid].kind == EC_KIND_STRUCT) == want_struct;
}

/* Copy between VM slots and a C struct (natural C layout). */
static void slots_to_c(const ec_HostType *ht, const ec_Value *v, unsigned char *c) {
    uint32_t i;
    memset(c, 0, ht->csize); /* padding */
    for (i = 0; i < ht->ncfields; i++) {
        const ec_CField *f = &ht->cfields[i];
        const ec_Value x = v[f->slot];
        unsigned char *p = c + f->offset;
        switch (f->k) {
        case 'b': { unsigned char b = x.u != 0; memcpy(p, &b, 1); break; }
        case 'a': { int8_t t = (int8_t)x.i; memcpy(p, &t, 1); break; }
        case 'y': { uint8_t t = (uint8_t)x.u; memcpy(p, &t, 1); break; }
        case 'h': { int16_t t = (int16_t)x.i; memcpy(p, &t, 2); break; }
        case 't': { uint16_t t = (uint16_t)x.u; memcpy(p, &t, 2); break; }
        case 'i': { int32_t t = (int32_t)x.i; memcpy(p, &t, 4); break; }
        case 'u': case 'c': { uint32_t t = (uint32_t)x.u; memcpy(p, &t, 4); break; }
        case 'l': memcpy(p, &x.i, 8); break;
        case 'U': memcpy(p, &x.u, 8); break;
        case 'f': memcpy(p, &x.f32, 4); break;
        case 'd': memcpy(p, &x.f64, 8); break;
        default: break;
        }
    }
}

static void c_to_slots(const ec_HostType *ht, const unsigned char *c, ec_Value *v) {
    uint32_t i;
    memset(v, 0, ht->nslots * sizeof *v);
    for (i = 0; i < ht->ncfields; i++) {
        const ec_CField *f = &ht->cfields[i];
        const unsigned char *p = c + f->offset;
        ec_Value *x = &v[f->slot];
        switch (f->k) {
        case 'b': x->u = p[0] != 0; break;
        case 'a': { int8_t t; memcpy(&t, p, 1); x->i = t; break; }
        case 'y': { uint8_t t; memcpy(&t, p, 1); x->u = t; break; }
        case 'h': { int16_t t; memcpy(&t, p, 2); x->i = t; break; }
        case 't': { uint16_t t; memcpy(&t, p, 2); x->u = t; break; }
        case 'i': { int32_t t; memcpy(&t, p, 4); x->i = t; break; }
        case 'u': { uint32_t t; memcpy(&t, p, 4); x->u = t; break; }
        case 'c': {
            /* scripts only ever see valid code points */
            uint32_t t;
            memcpy(&t, p, 4);
            x->u = (t > 0x10FFFF || (t >= 0xD800 && t <= 0xDFFF)) ? 0xFFFD : t;
            break;
        }
        case 'l': memcpy(&x->i, p, 8); break;
        case 'U': memcpy(&x->u, p, 8); break;
        case 'f': { float t; memcpy(&t, p, 4); x->u = 0; x->f32 = t; break; }
        case 'd': memcpy(&x->f64, p, 8); break;
        default: break;
        }
    }
}

ec_Status ec_push_struct(ec_State *S, const char *type, const void *data) {
    uint32_t tid;
    const ec_HostType *ht;
    ec_Dyn *d;
    ec_HostVal hv;
    int too_big = 0;
    if (!S || !data || !find_kind(S, type, 1, &tid)) return EC_ERR_ARG;
    ht = &S->hosttypes.items[tid];
    if (reserve1(S) != EC_OK) return EC_ERR_MEMORY;
    d = ec_dyn_new_len(S, ht->nslots, NULL, 1, &too_big);
    if (!d) return EC_ERR_MEMORY;
    c_to_slots(ht, (const unsigned char *)data, d->data);
    memset(&hv, 0, sizeof hv);
    hv.type = EC_TYPE_STRUCT;
    hv.tid = tid;
    hv.v.ref = d;
    return push_hv(S, &hv);
}

/* The slots of the host struct a value holds or points to, or NULL. */
static ec_Value *struct_slots(const ec_State *S, const ec_HostVal *hv, uint32_t tid) {
    const ec_Dyn *d = (const ec_Dyn *)hv->v.ref;
    uint32_t n = S->hosttypes.items[tid].nslots;
    if (!d || hv->tid != tid) return NULL;
    if (hv->type == EC_TYPE_STRUCT) return d->data;
    if (hv->type != EC_TYPE_POINTER) return NULL;
    /* the pointer may be stale: a dynamic array can shrink */
    if (hv->off < 0 || (uint64_t)hv->off + n > (uint64_t)d->len * d->esz) return NULL;
    return &d->data[hv->off];
}

ec_Status ec_to_struct(const ec_State *S, int index, const char *type, void *out) {
    const ec_HostVal *hv = slot_at(S, index);
    const ec_Value *v;
    uint32_t tid;
    if (!hv || !out || !find_kind(S, type, 1, &tid)) return EC_ERR_ARG;
    v = struct_slots(S, hv, tid);
    if (!v) return EC_ERR_ARG;
    slots_to_c(&S->hosttypes.items[tid], v, (unsigned char *)out);
    return EC_OK;
}

ec_Status ec_store_struct(ec_State *S, int index, const char *type, const void *data) {
    const ec_HostVal *hv = slot_at(S, index);
    ec_Value *v;
    uint32_t tid;
    if (!hv || !data || !find_kind(S, type, 1, &tid)) return EC_ERR_ARG;
    if (hv->type != EC_TYPE_POINTER || hv->cnst) return EC_ERR_ARG;
    v = struct_slots(S, hv, tid);
    if (!v) return EC_ERR_ARG;
    c_to_slots(&S->hosttypes.items[tid], (const unsigned char *)data, v);
    return EC_OK;
}

ec_Status ec_push_handle(ec_State *S, const char *type, void *ptr) {
    uint32_t tid;
    ec_HostVal hv;
    if (!S || !find_kind(S, type, 0, &tid)) return EC_ERR_ARG;
    if (reserve1(S) != EC_OK) return EC_ERR_MEMORY;
    memset(&hv, 0, sizeof hv);
    hv.type = EC_TYPE_HANDLE;
    hv.tid = tid;
    if (ptr) {
        hv.v.ref = ec_handle_get(S, tid, ptr);
        if (!hv.v.ref) return EC_ERR_MEMORY;
    }
    return push_hv(S, &hv);
}

void *ec_to_handle(const ec_State *S, int index, const char *type) {
    const ec_HostVal *hv = slot_at(S, index);
    const ec_Handle *h;
    uint32_t tid;
    if (!hv || hv->type != EC_TYPE_HANDLE || !hv->v.ref) return NULL;
    h = (const ec_Handle *)hv->v.ref;
    if (type && (!find_kind(S, type, 0, &tid) || tid != h->tid)) return NULL;
    return h->closed ? NULL : h->ptr;
}

void *ec_close_handle(ec_State *S, int index) {
    const ec_HostVal *hv = slot_at(S, index);
    ec_Handle *h;
    if (!hv || hv->type != EC_TYPE_HANDLE || !hv->v.ref) return NULL;
    h = (ec_Handle *)hv->v.ref;
    if (h->closed || S->hosttypes.items[h->tid].kind != EC_KIND_RESOURCE) return NULL;
    ec_handle_forget(S, h);
    h->closed = 1;
    return h->ptr;
}

/* ---- host declarations ------------------------------------------------------------- */

/* Mark the declarations parsed from host block `hd`. */
static void mark_host_decls(const ec_State *S, const ec_HostDecl *hd, ec_Decl **decls, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        ec_Decl *d = decls[i];
        d->is_host = 1;
        d->host_index = -1;
        if (hd->kind == HD_TYPE && d->kind == D_STRUCT) {
            d->host_index = hd->index;
            d->u.struct_.opaque = S->hosttypes.items[hd->index].kind != EC_KIND_STRUCT;
        } else if (hd->kind == HD_NATIVE && d->kind == D_FUNC) {
            d->host_index = hd->index;
        }
    }
}

int ec_parse_host_decls(ec_State *S, ec_Arena *arena, ec_Interns *interns, ec_Ast *out) {
    EC_VEC(ec_Decl *) all = {NULL, 0, 0};
    size_t i;
    int ok = 1, err = 0;
    out->file = DECLS_FILE;
    out->decls = NULL;
    out->ndecls = 0;
    for (i = 0; i < S->hostdecls.count && ok; i++) {
        const ec_HostDecl *hd = &S->hostdecls.items[i];
        ec_Ast part;
        if (ec_parse(arena, interns, &S->diags, hd->file, hd->src, hd->len, out, NULL, 0, 1,
                     EC_PARSE_DECLS_ONLY, &part) != 0 ||
            arena->oom) {
            ok = 0;
            break;
        }
        mark_host_decls(S, hd, part.decls, part.ndecls);
        EC_VEC_RESERVE(&S->alloc, &all, all.count + part.ndecls, &err);
        if (err) {
            arena->oom = 1;
            ok = 0;
            break;
        }
        if (part.ndecls) memcpy(all.items + all.count, part.decls, part.ndecls * sizeof *part.decls);
        all.count += part.ndecls;
        /* later blocks see the type names of earlier ones */
        if (all.count) {
            out->decls = (ec_Decl **)ec_arena_dup(arena, all.items, all.count * sizeof *all.items);
            if (!out->decls) {
                arena->oom = 1;
                ok = 0;
            }
        }
        out->ndecls = all.count;
    }
    EC_VEC_FREE(&S->alloc, &all);
    return ok ? 0 : -1;
}

/* Checking a new host declaration block: everything declared so far plus
 * the new block is parsed and type-checked. */
typedef struct HostCheck {
    ec_Arena   arena;
    ec_Interns interns;
    ec_Ast     ast;
    size_t     first;  /* index of the new block's first declaration */
    size_t     errors; /* error count before */
} HostCheck;

static void hd_free(ec_State *S, ec_HostDecl *hd) {
    if (hd->src) ec_mem_free(&S->alloc, hd->src, hd->len + 1);
    ec_mem_free_str(&S->alloc, hd->file);
}

static void hd_pop(ec_State *S) {
    S->hostdecls.count--;
    hd_free(S, &S->hostdecls.items[S->hostdecls.count]);
}

/* Add a block and check everything. Returns EC_OK (hc is then live; finish
 * with hc_end), EC_ERR_ARG or EC_ERR_MEMORY (the block is removed). */
static ec_Status hc_begin(ec_State *S, HostCheck *hc, int kind, int32_t index, const char *file,
                          const char *src, size_t len) {
    ec_HostDecl hd;
    int err = 0;
    ec_Status st = EC_OK;
    memset(&hd, 0, sizeof hd);
    hd.kind = kind;
    hd.index = index;
    hd.len = len;
    hd.src = (char *)ec_mem_alloc(&S->alloc, len + 1);
    hd.file = ec_mem_strdup(&S->alloc, file);
    if (hd.src) {
        memcpy(hd.src, src, len);
        hd.src[len] = '\0';
    }
    if (hd.src && hd.file) EC_VEC_PUSH(&S->alloc, &S->hostdecls, hd, &err);
    if (!hd.src || !hd.file || err) {
        hd_free(S, &hd);
        return EC_ERR_MEMORY;
    }
    hc->errors = S->diags.error_count;
    S->alloc.limit_hit = 0;
    ec_arena_init(&hc->arena, &S->alloc);
    ec_interns_init(&hc->interns, &hc->arena);
    if (ec_parse_host_decls(S, &hc->arena, &hc->interns, &hc->ast) != 0 || hc->arena.oom) {
        st = hc->arena.oom ? EC_ERR_MEMORY : EC_ERR_ARG;
    } else {
        size_t i, n = 0;
        /* declarations of the earlier blocks come first */
        for (i = 0; i < hc->ast.ndecls; i++)
            if (hc->ast.decls[i]->file != hd.file) n++;
        hc->first = n;
        hc->ast.file = hd.file;
        if (ec_check(&hc->arena, &hc->interns, &S->diags, &hc->ast, NULL, 0) != 0 || hc->arena.oom)
            st = hc->arena.oom ? EC_ERR_MEMORY : EC_ERR_ARG;
    }
    if (st == EC_OK && S->diags.error_count > hc->errors) st = EC_ERR_ARG;
    if (st != EC_OK) {
        ec_interns_free(&hc->interns);
        ec_arena_free(&hc->arena);
        hd_pop(S);
    }
    return st;
}

static ec_Status hc_end(ec_State *S, HostCheck *hc, ec_Status st) {
    ec_interns_free(&hc->interns);
    ec_arena_free(&hc->arena);
    if (st == EC_OK && S->diags.error_count > hc->errors) st = EC_ERR_ARG;
    if (st != EC_OK) hd_pop(S);
    return st;
}

static void decl_error(ec_State *S, const ec_Decl *d, ec_Span sp, const char *fmt, ...)
    EC_PRINTF_LIKE(4, 5);
static void decl_error(ec_State *S, const ec_Decl *d, ec_Span sp, const char *fmt, ...) {
    char msg[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    ec_diag_add(&S->diags, EC_SEV_ERROR, d ? d->file : DECLS_FILE, sp.start.line, sp.start.col, 0,
                0, "%s", msg);
}

static int valid_name(const char *s) {
    size_t i;
    if (!s || !s[0] || (s[0] >= '0' && s[0] <= '9')) return 0;
    for (i = 0; s[i]; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_'))
            return 0;
    }
    return i < 200;
}

/* Host declarations change what scripts are checked against, so they are
 * not allowed while a run is in progress or suspended. */
static int running(ec_State *S, const char *what) {
    if (!S->nframes) return 0;
    ec_diag_add(&S->diags, EC_SEV_ERROR, NULL, 0, 0, 0, 0,
                "%s cannot be used while a script is running or suspended", what);
    return 1;
}

ec_Status ec_declare(ec_State *S, const char *decls) {
    HostCheck hc;
    ec_Status st;
    size_t i;
    if (!S || !decls) return EC_ERR_ARG;
    if (running(S, "ec_declare")) return EC_ERR_ARG;
    st = hc_begin(S, &hc, HD_DECLS, -1, DECLS_FILE, decls, strlen(decls));
    if (st != EC_OK) return st;
    for (i = hc.first; i < hc.ast.ndecls; i++) {
        const ec_Decl *d = hc.ast.decls[i];
        if (d->is_export) {
            decl_error(S, d, d->span, "host declarations cannot be exported");
            continue;
        }
        switch (d->kind) {
        case D_ENUM: case D_TYPEDEF: break;
        case D_VAR:
            if (!d->sym || !d->sym->is_const) {
                decl_error(S, d, d->name_span,
                           "'%s' must be a constant: the host can only declare constants, "
                           "enums and typedefs",
                           d->name);
            } else if (d->sym->cv.kind == CV_NONE) {
                decl_error(S, d, d->name_span, "constant '%s' must have a constant value",
                           d->name);
            }
            break;
        case D_STRUCT:
            decl_error(S, d, d->name_span,
                       "struct '%s' cannot be declared here; register host structs with "
                       "ec_register_type",
                       d->name);
            break;
        case D_FUNC:
            decl_error(S, d, d->name_span,
                       "function '%s' cannot be declared here; register native functions with "
                       "ec_register_native",
                       d->name);
            break;
        default:
            decl_error(S, d, d->span, "only constants, enums and typedefs can be declared here");
            break;
        }
    }
    return hc_end(S, &hc, EC_OK);
}

/* Natural C size and alignment of a plain-data type. */
static void c_size_align(const ec_Type *t, uint64_t *size, uint64_t *align) {
    size_t i;
    switch (t->kind) {
    case TY_BOOL: case TY_I8: case TY_U8: *size = *align = 1; return;
    case TY_I16: case TY_U16: *size = *align = 2; return;
    case TY_I32: case TY_U32: case TY_CHAR: case TY_F32: *size = *align = 4; return;
    case TY_I64: case TY_U64: case TY_F64: *size = *align = 8; return;
    case TY_ARRAY: {
        uint64_t es, ea;
        c_size_align(t->elem, &es, &ea);
        *size = es * t->len;
        *align = ea;
        return;
    }
    case TY_STRUCT: {
        uint64_t off = 0, maxa = 1;
        for (i = 0; i < t->nfields; i++) {
            uint64_t fs, fa;
            c_size_align(t->fields[i].type, &fs, &fa);
            if (!fa) fa = 1;
            off = (off + fa - 1) / fa * fa + fs;
            if (fa > maxa) maxa = fa;
        }
        *size = (off + maxa - 1) / maxa * maxa;
        *align = maxa;
        return;
    }
    default: *size = *align = 0; return;
    }
}

typedef EC_VEC(ec_CField) CFieldVec;

/* Flatten type t at VM slot `slot` and C offset `off` into scalars.
 * Returns 0, -1 for a type that has no C layout (*bad = it), -2 on OOM. */
static int flatten_c(ec_State *S, const ec_Type *t, uint32_t slot, uint64_t off, CFieldVec *out,
                     const ec_Type **bad) {
    ec_CField f;
    int err = 0;
    size_t i;
    f.k = 0;
    switch (t->kind) {
    case TY_BOOL: f.k = 'b'; break;
    case TY_CHAR: f.k = 'c'; break;
    case TY_I8: f.k = 'a'; break;
    case TY_I16: f.k = 'h'; break;
    case TY_I32: f.k = 'i'; break;
    case TY_I64: f.k = 'l'; break;
    case TY_U8: f.k = 'y'; break;
    case TY_U16: f.k = 't'; break;
    case TY_U32: f.k = 'u'; break;
    case TY_U64: f.k = 'U'; break;
    case TY_F32: f.k = 'f'; break;
    case TY_F64: f.k = 'd'; break;
    case TY_ARRAY: {
        uint64_t es, ea;
        c_size_align(t->elem, &es, &ea);
        for (i = 0; i < t->len; i++) {
            int rc = flatten_c(S, t->elem, slot + (uint32_t)i * t->elem->slots, off + i * es, out,
                               bad);
            if (rc) return rc;
        }
        return 0;
    }
    case TY_STRUCT:
        if (t->opaque || !t->decl || !t->decl->is_host) break;
        {
            uint64_t o = off;
            for (i = 0; i < t->nfields; i++) {
                uint64_t fs, fa;
                int rc;
                c_size_align(t->fields[i].type, &fs, &fa);
                if (!fa) {
                    *bad = t->fields[i].type;
                    return -1;
                }
                o = (o + fa - 1) / fa * fa;
                rc = flatten_c(S, t->fields[i].type, slot + t->fields[i].offset, o, out, bad);
                if (rc) return rc;
                o += fs;
            }
        }
        return 0;
    default: break;
    }
    if (!f.k) {
        *bad = t;
        return -1;
    }
    f.slot = slot;
    f.offset = (uint32_t)off;
    EC_VEC_PUSH(&S->alloc, out, f, &err);
    return err ? -2 : 0;
}

static void hosttype_free(ec_State *S, ec_HostType *h) {
    if (h->cfields)
        ec_mem_free(&S->alloc, h->cfields, (h->ncfields ? h->ncfields : 1) * sizeof *h->cfields);
    ec_mem_free_str(&S->alloc, h->name);
}

/* Compute the C layout of the host struct just declared. */
static ec_Status struct_layout(ec_State *S, const HostCheck *hc, const ec_TypeDesc *desc,
                               uint32_t tid) {
    const ec_Decl *d = NULL;
    const ec_Type *t, *bad = NULL;
    CFieldVec cf = {NULL, 0, 0};
    uint64_t size, align;
    ec_Status st = EC_OK;
    int rc;
    size_t i;
    for (i = hc->first; i < hc->ast.ndecls; i++)
        if (hc->ast.decls[i]->kind == D_STRUCT) d = hc->ast.decls[i];
    if (!d || !d->sym || !d->sym->type || hc->ast.ndecls - hc->first != 1) {
        decl_error(S, d, d ? d->span : hc->ast.decls[hc->first]->span,
                   "the fields of struct '%s' must be member declarations only", desc->name);
        return EC_ERR_ARG;
    }
    t = d->sym->type;
    rc = flatten_c(S, t, 0, 0, &cf, &bad);
    c_size_align(t, &size, &align);
    if (rc == -2) {
        st = EC_ERR_MEMORY;
    } else if (rc == -1) {
        char tn[160];
        ec_ty_name(bad, tn, sizeof tn);
        decl_error(S, d, d->name_span,
                   "struct '%s' is shared with C by layout, so its members must be numbers, "
                   "bool, char, fixed-size arrays or host structs, not '%s'",
                   desc->name, tn);
        st = EC_ERR_ARG;
    } else if (t->nfields == 0) {
        decl_error(S, d, d->name_span, "struct '%s' has no members", desc->name);
        st = EC_ERR_ARG;
    } else if (desc->size && desc->size != size) {
        decl_error(S, d, d->name_span,
                   "struct '%s' has %llu bytes with these members, but the C struct has %llu "
                   "(the members must match the C struct exactly)",
                   desc->name, (unsigned long long)size, (unsigned long long)desc->size);
        st = EC_ERR_ARG;
    }
    if (st == EC_OK) {
        ec_HostType *h = &S->hosttypes.items[tid];
        h->nslots = t->slots;
        h->csize = (size_t)size;
        h->ncfields = (uint32_t)cf.count;
        h->cfields = (ec_CField *)ec_mem_alloc_array(&S->alloc, cf.count ? cf.count : 1,
                                                     sizeof *h->cfields);
        if (!h->cfields) st = EC_ERR_MEMORY;
        else if (cf.count) memcpy(h->cfields, cf.items, cf.count * sizeof *cf.items);
    }
    EC_VEC_FREE(&S->alloc, &cf);
    return st;
}

ec_Status ec_register_type(ec_State *S, const ec_TypeDesc *desc) {
    ec_HostType ht;
    HostCheck hc;
    ec_Status st;
    char *src;
    char file[260];
    size_t n;
    int err = 0;
    uint32_t tid;

    if (!S || !desc) return EC_ERR_ARG;
    if (running(S, "ec_register_type")) return EC_ERR_ARG;
    if (desc->kind != EC_KIND_STRUCT && desc->kind != EC_KIND_HANDLE &&
        desc->kind != EC_KIND_RESOURCE) {
        ec_diag_add(&S->diags, EC_SEV_ERROR, NULL, 0, 0, 0, 0,
                    "ec_register_type: unknown kind %d", (int)desc->kind);
        return EC_ERR_ARG;
    }
    if (!valid_name(desc->name)) {
        ec_diag_add(&S->diags, EC_SEV_ERROR, NULL, 0, 0, 0, 0,
                    "ec_register_type: '%s' is not a valid type name",
                    desc->name ? desc->name : "(null)");
        return EC_ERR_ARG;
    }
    if (desc->kind == EC_KIND_STRUCT && !desc->fields) {
        ec_diag_add(&S->diags, EC_SEV_ERROR, NULL, 0, 0, 0, 0,
                    "ec_register_type: struct '%s' needs its fields", desc->name);
        return EC_ERR_ARG;
    }

    memset(&ht, 0, sizeof ht);
    ht.kind = desc->kind;
    ht.finalize = desc->kind == EC_KIND_RESOURCE ? desc->finalize : NULL;
    ht.ud = desc->ud;
    ht.name = ec_mem_strdup(&S->alloc, desc->name);
    if (ht.name) EC_VEC_PUSH(&S->alloc, &S->hosttypes, ht, &err);
    if (!ht.name || err) {
        ec_mem_free_str(&S->alloc, ht.name);
        return EC_ERR_MEMORY;
    }
    tid = (uint32_t)(S->hosttypes.count - 1);

    /* The type as EasyC source: the struct, or an empty struct for a handle
     * (mark_host_decls makes it opaque). */
    n = strlen(desc->name) + (desc->fields ? strlen(desc->fields) : 0) + 32;
    src = (char *)ec_mem_alloc(&S->alloc, n);
    if (!src) {
        st = EC_ERR_MEMORY;
    } else {
        if (desc->kind == EC_KIND_STRUCT)
            snprintf(src, n, "struct %s {\n%s\n};", desc->name, desc->fields);
        else snprintf(src, n, "struct %s {};", desc->name);
        snprintf(file, sizeof file, "<host type %s>", desc->name);
        st = hc_begin(S, &hc, HD_TYPE, (int32_t)tid, file, src, strlen(src));
        ec_mem_free(&S->alloc, src, n);
        if (st == EC_OK) {
            if (desc->kind == EC_KIND_STRUCT) st = struct_layout(S, &hc, desc, tid);
            st = hc_end(S, &hc, st);
        }
    }
    if (st != EC_OK) {
        hosttype_free(S, &S->hosttypes.items[tid]);
        S->hosttypes.count--;
    }
    return st;
}

/* ---- native functions ----------------------------------------------------------- */

static int exchangeable(ec_State *S, const ec_Type *t, int *oom) {
    char *sig = ec_xsig_build(&S->alloc, t, NULL, 0, oom);
    if (!sig) return 0;
    ec_mem_free_str(&S->alloc, sig);
    return 1;
}

/* Parse a host function's signature into its parameter table. */
static int parse_params(ec_State *S, ec_HostFunc *hf) {
    const char *p;
    int n = ec_xsig_split(hf->sig, strlen(hf->sig), &hf->ret, &p), i;
    if (n < 0) return -1;
    hf->nparams = (uint32_t)n;
    hf->params = (ec_XType *)ec_mem_alloc_array(&S->alloc, n ? (size_t)n : 1, sizeof *hf->params);
    if (!hf->params) return -2;
    for (i = 0; i < n; i++) ec_xsig_next(&p, &hf->params[i]);
    return 0;
}

static void hostfn_free(ec_State *S, ec_HostFunc *hf) {
    ec_mem_free_str(&S->alloc, hf->name);
    ec_mem_free_str(&S->alloc, hf->sig);
    if (hf->params)
        ec_mem_free(&S->alloc, hf->params, (hf->nparams ? hf->nparams : 1) * sizeof *hf->params);
    memset(hf, 0, sizeof *hf);
}

/* Validate the native prototype just declared and fill in hostfns[idx]. */
static ec_Status native_sig(ec_State *S, const HostCheck *hc, size_t idx) {
    const ec_Decl *d = hc->ast.ndecls - hc->first == 1 ? hc->ast.decls[hc->first] : NULL;
    ec_HostFunc *h = &S->hostfns.items[idx];
    const ec_Sym *s;
    char tn[160];
    int oom = 0;
    size_t i;
    if (!d || d->kind != D_FUNC) {
        ec_Span none;
        memset(&none, 0, sizeof none);
        decl_error(S, d, d ? d->span : none,
                   "a native prototype must declare exactly one function, e.g. "
                   "\"int add(int a, int b)\"");
        return EC_ERR_ARG;
    }
    if (d->is_export) {
        decl_error(S, d, d->span, "a native prototype cannot be exported");
        return EC_ERR_ARG;
    }
    if (strcmp(d->name, "main") == 0 || ec_check_is_builtin(d->name)) {
        decl_error(S, d, d->name_span, "'%s' is a built-in name and cannot be a native function",
                   d->name);
        return EC_ERR_ARG;
    }
    s = d->sym;
    for (i = 0; i < s->nparams; i++) {
        if (exchangeable(S, s->params[i], &oom)) continue;
        if (oom) return EC_ERR_MEMORY;
        ec_ty_name(s->params[i], tn, sizeof tn);
        decl_error(S, d, d->u.func.params[i].te->span,
                   "parameter '%s' of native function '%s' has type '%s', which cannot be "
                   "passed between C and EasyC (use bool, char, string, numbers, host structs "
                   "and handles, or function pointers)",
                   d->u.func.params[i].name, d->name, tn);
        return EC_ERR_ARG;
    }
    if (!exchangeable(S, s->type, &oom)) {
        if (oom) return EC_ERR_MEMORY;
        ec_ty_name(s->type, tn, sizeof tn);
        decl_error(S, d, d->u.func.ret->span,
                   "native function '%s' returns '%s', which cannot be passed between C and "
                   "EasyC (use void, bool, char, string, numbers, host structs and handles, or "
                   "function pointers)",
                   d->name, tn);
        return EC_ERR_ARG;
    }
    h->name = ec_mem_strdup(&S->alloc, d->name);
    h->sig = ec_xsig_build(&S->alloc, s->type, s->params, s->nparams, &oom);
    if (!h->name || !h->sig || parse_params(S, h) != 0) return EC_ERR_MEMORY;
    return EC_OK;
}

ec_Status ec_register_native(ec_State *S, const char *prototype, ec_NativeFn fn, void *ud) {
    ec_HostFunc hf;
    HostCheck hc;
    ec_Status st;
    size_t plen, idx;
    char *src;
    int err = 0;

    if (!S || !prototype || !fn) return EC_ERR_ARG;
    if (running(S, "ec_register_native")) return EC_ERR_ARG;
    memset(&hf, 0, sizeof hf);
    EC_VEC_PUSH(&S->alloc, &S->hostfns, hf, &err);
    if (err) return EC_ERR_MEMORY;
    idx = S->hostfns.count - 1;

    plen = strlen(prototype);
    src = (char *)ec_mem_alloc(&S->alloc, plen + 4);
    if (!src) {
        S->hostfns.count--;
        return EC_ERR_MEMORY;
    }
    memcpy(src, prototype, plen);
    memcpy(src + plen, " {}", 4); /* parse it as a function with an empty body */
    st = hc_begin(S, &hc, HD_NATIVE, (int32_t)idx, PROTO_FILE, src, plen + 3);
    ec_mem_free(&S->alloc, src, plen + 4);
    if (st == EC_OK) {
        st = native_sig(S, &hc, idx);
        st = hc_end(S, &hc, st);
    }
    if (st != EC_OK) {
        hostfn_free(S, &S->hostfns.items[idx]);
        S->hostfns.count--;
        return st;
    }
    S->hostfns.items[idx].fn = fn;
    S->hostfns.items[idx].ud = ud;
    return EC_OK;
}

ec_Status ec_throw(ec_State *S, int code, const char *fmt, ...) {
    va_list ap;
    if (!S) return EC_ERR_RUNTIME;
    S->native_msg[0] = '\0';
    if (fmt) {
        va_start(ap, fmt);
        vsnprintf(S->native_msg, sizeof S->native_msg, fmt, ap);
        va_end(ap);
    }
    S->native_thrown = 1;
    S->native_code = code;
    return EC_ERR_RUNTIME;
}

/* ---- calling script functions ---------------------------------------------------------- */

static ec_Status call_error(ec_State *S, const char *file, int nargs, const char *fmt, ...)
    EC_PRINTF_LIKE(4, 5);
static ec_Status call_error(ec_State *S, const char *file, int nargs, const char *fmt, ...) {
    char msg[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    ec_diag_add(&S->diags, EC_SEV_ERROR, file, 0, 0, 0, 0, "%s", msg);
    ec_pop(S, nargs);
    return EC_ERR_ARG;
}

/* Push the result of a finished call of fn. */
static ec_Status push_result(ec_State *S, const ec_Function *fn, const ec_Value *results) {
    ec_HostVal hv;
    if (fn->ret.k == 'v') return EC_OK;
    if (reserve1(S) != EC_OK) return EC_ERR_MEMORY;
    if (ec_slots_to_host(S, &fn->ret, results, &hv) != 0) return EC_ERR_MEMORY;
    return push_hv(S, &hv);
}

/* Free a buffer of n + 1 values made by invoke(), unless it is the stack buffer. */
static void free_buf(ec_State *S, ec_Value *buf, const ec_Value *stack_buf, uint32_t n) {
    if (buf && buf != stack_buf) ec_mem_free(&S->alloc, buf, (n + 1) * sizeof *buf);
}

int ec_make_functions(ec_State *S, ec_Module *m) {
    uint32_t i, k;
    for (i = 0; i < m->nfuncs; i++) {
        ec_Func *f = &m->funcs[i];
        ec_Function *fn;
        const char *p;
        int np;
        if (!f->sig) continue;
        fn = (ec_Function *)ec_arena_alloc(&m->arena, sizeof *fn);
        if (!fn) return -1;
        np = ec_xsig_split(f->sig, strlen(f->sig), &fn->ret, &p);
        if (np < 0) return -1; /* cannot happen: the compiler built the signature */
        fn->params =
            (ec_XType *)ec_arena_alloc(&m->arena, (np ? (size_t)np : 1) * sizeof *fn->params);
        if (!fn->params) return -1;
        fn->func = f;
        fn->mod = m;
        fn->nparams = (uint32_t)np;
        for (k = 0; k < fn->nparams; k++) {
            ec_xsig_next(&p, &fn->params[k]);
            fn->arg_slots += ec_xtype_slots(S, &fn->params[k]);
        }
        fn->ret_slots = ec_xtype_slots(S, &fn->ret);
        f->handle = fn;
    }
    return 0;
}

/* Call fn with the top nargs values (the caller has checked there are that many). */
static ec_Status invoke(ec_State *S, const ec_Function *fn, int nargs) {
    const char *name = fn->func->name, *file = fn->mod->file;
    /* Most calls need only a few slots: avoid allocating for them. */
    ec_Value vbuf[8], rbuf[8];
    ec_Value *vals, *results;
    uint32_t nslots = fn->arg_slots, rslots = fn->ret_slots, off, i;
    size_t first;
    ec_Status st;

    if ((uint32_t)nargs != fn->nparams)
        return call_error(S, file, nargs, "'%s' expects %u argument%s but %d %s given", name,
                          (unsigned)fn->nparams, fn->nparams == 1 ? "" : "s", nargs,
                          nargs == 1 ? "was" : "were");
    vals = nslots + 1 <= 8 ? vbuf
                           : (ec_Value *)ec_mem_alloc_array(&S->alloc, nslots + 1, sizeof *vals);
    results = rslots + 1 <= 8
                  ? rbuf
                  : (ec_Value *)ec_mem_alloc_array(&S->alloc, rslots + 1, sizeof *results);
    if (!vals || !results) {
        free_buf(S, vals, vbuf, nslots);
        free_buf(S, results, rbuf, rslots);
        ec_pop(S, nargs);
        return EC_ERR_MEMORY;
    }
    first = S->hstack.count - (size_t)nargs;
    for (off = 0, i = 0; i < fn->nparams; i++) {
        const ec_XType *xt = &fn->params[i];
        char why[160], tn[160];
        int rc = ec_host_to_slots(S, &S->hstack.items[first + i], xt, &vals[off], why, sizeof why);
        if (rc != 0) {
            free_buf(S, vals, vbuf, nslots);
            free_buf(S, results, rbuf, rslots);
            ec_xtype_name(S, xt, tn, sizeof tn);
            if (rc == -2)
                return call_error(S, file, nargs,
                                  "argument %u of '%s' is %s, which does not fit in '%s'",
                                  (unsigned)(i + 1), name, why, tn);
            return call_error(S, file, nargs, "argument %u of '%s' must be '%s', not %s",
                              (unsigned)(i + 1), name, tn, why);
        }
        off += ec_xtype_slots(S, xt);
    }
    /* No collection can run before the VM copies the arguments to its stack. */
    ec_pop(S, nargs);
    memset(results, 0, (rslots + 1) * sizeof *results);
    st = ec_vm_run(S, fn->mod, (uint32_t)(fn->func - fn->mod->funcs), vals, nslots, results,
                   rslots);
    free_buf(S, vals, vbuf, nslots);
    if (st == EC_YIELD) {
        S->susp = SUSP_CALL;
        S->susp_fn = fn;
    } else if (st == EC_OK) {
        st = push_result(S, fn, results);
    }
    free_buf(S, results, rbuf, rslots);
    return st;
}

int ec_suspended_check(ec_State *S, const char *file, const char *what) {
    if (S->in_hook) {
        ec_diag_add(&S->diags, EC_SEV_ERROR, file, 0, 0, 0, 0,
                    "%s cannot be used inside a debug hook", what);
        return 1;
    }
    if (S->susp == SUSP_NONE || S->in_native) return 0;
    ec_diag_add(&S->diags, EC_SEV_ERROR, file, 0, 0, 0, 0,
                "%s: a run is suspended (finish it with ec_resume or drop it with ec_cancel)",
                what);
    return 1;
}

/* The checks every call from C makes before invoke(): no suspended run, and
 * nargs values on the stack. `what` names the API function. */
static ec_Status call_check(ec_State *S, const char *file, int nargs, const char *what) {
    if (ec_suspended_check(S, file, what)) {
        ec_pop(S, nargs);
        return EC_ERR_ARG;
    }
    if ((size_t)nargs > S->hstack.count - S->hbase)
        return call_error(S, file, 0, "%s: %d arguments requested but the stack holds %d", what,
                          nargs, ec_get_top(S));
    return EC_OK;
}

/* The exported function `name` of m, or NULL with a diagnostic about `nargs`
 * arguments to pop (call_error) if there is none or C cannot call it. */
static const ec_Function *lookup(ec_State *S, ec_Module *m, const char *name, int nargs) {
    int32_t fi = ec_module_find_func(m, name);
    if (fi < 0) {
        call_error(S, m->file, nargs, "module has no function named '%s'", name);
        return NULL;
    }
    if (!m->funcs[fi].is_export) {
        call_error(S, m->file, nargs,
                   "function '%s' is not exported (declare it with 'export' to call it from C)",
                   name);
        return NULL;
    }
    if (!m->funcs[fi].handle) {
        call_error(S, m->file, nargs,
                   "function '%s' cannot be called from C: its parameters and result must be "
                   "types that can be passed between C and EasyC",
                   name);
        return NULL;
    }
    return m->funcs[fi].handle;
}

ec_Status ec_call(ec_State *S, ec_Module *m, const char *name, int nargs) {
    const ec_Function *fn;
    ec_Status st;
    if (!S || !m || !name || nargs < 0) return EC_ERR_ARG;
    if ((st = call_check(S, m->file, nargs, "ec_call")) != EC_OK) return st;
    fn = lookup(S, m, name, nargs);
    return fn ? invoke(S, fn, nargs) : EC_ERR_ARG;
}

ec_Status ec_call_value(ec_State *S, int fn_index, int nargs) {
    const ec_HostVal *hv;
    const ec_Func *f;
    ec_Status st;
    if (!S || nargs < 0) return EC_ERR_ARG;
    if ((st = call_check(S, NULL, nargs, "ec_call_value")) != EC_OK) return st;
    hv = slot_at(S, fn_index);
    if (!hv || hv->type != EC_TYPE_FUNCTION)
        return call_error(S, NULL, nargs,
                          "ec_call_value: the value at index %d is not a function", fn_index);
    f = (const ec_Func *)hv->v.ref;
    if (!f) return call_error(S, NULL, nargs, "ec_call_value: the function pointer is NULL");
    if (!f->handle) /* not expected: function values reach C only with a signature */
        return call_error(S, f->mod->file, nargs, "function '%s' cannot be called from C",
                          f->name);
    return invoke(S, f->handle, nargs);
}

const ec_Function *ec_find_function(ec_State *S, ec_Module *m, const char *name) {
    if (!S || !m || !name) return NULL;
    return lookup(S, m, name, 0);
}

ec_Status ec_call_function(ec_State *S, const ec_Function *fn, int nargs) {
    ec_Status st;
    if (!S || nargs < 0) return EC_ERR_ARG;
    if ((st = call_check(S, fn ? fn->mod->file : NULL, nargs, "ec_call_function")) != EC_OK)
        return st;
    if (!fn)
        return call_error(S, NULL, nargs,
                          "ec_call_function: the function is NULL (did ec_find_function fail?)");
    return invoke(S, fn, nargs);
}

const ec_Function *ec_to_function(const ec_State *S, int index) {
    const ec_HostVal *hv;
    if (!S) return NULL;
    hv = slot_at(S, index);
    if (!hv || hv->type != EC_TYPE_FUNCTION || !hv->v.ref) return NULL;
    return ((const ec_Func *)hv->v.ref)->handle;
}

ec_Status ec_push_function(ec_State *S, const ec_Function *fn) {
    ec_Value v;
    memset(&v, 0, sizeof v);
    v.ref = fn ? (void *)fn->func : NULL;
    return push(S, EC_TYPE_FUNCTION, v);
}

ec_Status ec_resume(ec_State *S) {
    ec_Value results[2], *res = results;
    uint32_t n;
    ec_SuspKind kind;
    ec_Status st;
    if (!S || S->susp == SUSP_NONE || S->in_native || S->in_hook) return EC_ERR_ARG;
    kind = S->susp;
    n = kind == SUSP_CALL ? S->susp_fn->ret_slots : 1;
    if (n > 2) {
        res = (ec_Value *)ec_mem_alloc_array(&S->alloc, n, sizeof *res);
        if (!res) return EC_ERR_MEMORY;
    }
    memset(res, 0, (n > 2 ? n : 2) * sizeof *res);
    S->susp = SUSP_NONE;
    st = ec_vm_resume(S, res, n);
    if (st == EC_YIELD) {
        S->susp = kind; /* susp_fn and susp_exit are unchanged */
    } else if (st == EC_OK) {
        if (kind == SUSP_CALL) st = push_result(S, S->susp_fn, res);
        else if (S->susp_exit) *S->susp_exit = (int)res[0].i;
    }
    if (res != results) ec_mem_free(&S->alloc, res, n * sizeof *res);
    return st;
}

void ec_cancel(ec_State *S) {
    if (!S || S->susp == SUSP_NONE || S->in_native || S->in_hook) return;
    S->susp = SUSP_NONE;
    ec_vm_cancel(S);
}

/* ---- files ------------------------------------------------------------------------------- */

ec_Status ec_load_file(ec_State *S, const char *path, ec_Module **out) {
    char *data = NULL;
    size_t len = 0;
    ec_Status st;
    if (out) *out = NULL;
    if (!S || !path) return EC_ERR_ARG;
    if (!S->read_file) {
        ec_diag_add(&S->diags, EC_SEV_ERROR, path, 0, 0, 0, 0,
                    "cannot load files: file access is disabled (no ec_Config.read_file)");
        return EC_ERR_LOAD;
    }
    if (S->read_file(S->file_ud, path, &data, &len) != 0 || (!data && len)) {
        ec_diag_add(&S->diags, EC_SEV_ERROR, path, 0, 0, 0, 0, "cannot read '%s'", path);
        return EC_ERR_LOAD;
    }
    st = ec_load(S, path, data ? data : "", len, out);
    if (data && S->free_file) S->free_file(S->file_ud, data, len);
    return st;
}

/* ---- errors -------------------------------------------------------------------------------- */

/* Append s[0..n) and a NUL to the error store at *pos; returns its start. */
static const char *store(ec_State *S, size_t *pos, const char *s, size_t n) {
    char *dst = S->err_store + *pos;
    size_t room = sizeof S->err_store - *pos;
    if (room == 0) return "";
    if (n >= room) n = room - 1;
    if (n) memcpy(dst, s, n);
    dst[n] = '\0';
    *pos += n + 1;
    return dst;
}

void ec_set_last_error(ec_State *S, ec_Status st, const char *file, uint32_t line, uint32_t col,
                       const char *msg, size_t msglen, int code, const char *trace,
                       size_t tracelen) {
    size_t pos = 0;
    ec_ErrorInfo *e = &S->last_error;
    if (msglen > 1024) msglen = 1024;
    e->status = st;
    e->message = store(S, &pos, msg, msglen);
    e->file = store(S, &pos, file ? file : "", file ? strlen(file) : 0);
    e->trace = store(S, &pos, trace, tracelen);
    e->code = code;
    e->line = line;
    e->col = col;
    S->has_error = 1;
}

const ec_ErrorInfo *ec_last_error(const ec_State *S) {
    return S && S->has_error ? &S->last_error : NULL;
}

void ec_embed_free(ec_State *S) {
    size_t i;
    while (S->refs) ec_ref_release(S, S->refs);
    for (i = 0; i < S->hostfns.count; i++) hostfn_free(S, &S->hostfns.items[i]);
    EC_VEC_FREE(&S->alloc, &S->hostfns);
    for (i = 0; i < S->hosttypes.count; i++) hosttype_free(S, &S->hosttypes.items[i]);
    EC_VEC_FREE(&S->alloc, &S->hosttypes);
    for (i = 0; i < S->hostdecls.count; i++) hd_free(S, &S->hostdecls.items[i]);
    EC_VEC_FREE(&S->alloc, &S->hostdecls);
    EC_VEC_FREE(&S->alloc, &S->hstack);
    ec_mem_free(&S->alloc, (void *)S->htab, S->htab_cap * sizeof *S->htab);
    S->htab = NULL;
    S->htab_cap = S->htab_count = 0;
}
