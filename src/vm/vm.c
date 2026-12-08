/*
 * vm.c - the bytecode interpreter.
 *
 * Calls between EasyC functions push an ec_Frame and continue in the same
 * dispatch loop, so script recursion never grows the C stack (plan 4.1).
 * Every check that can fail (bounds, overflow, conversions, NULL pointers)
 * raises an EasyC error instead of invoking undefined behavior. Errors unwind
 * through each function's handler table (catch blocks and pending defers);
 * instruction-limit, interrupt and memory errors cannot be caught.
 *
 * Garbage is collected only at the start of instructions that allocate
 * (GC_CHECK), when every live reference is in a frame slot, a global or the
 * heap. If an allocation fails, the instruction is retried once after a full
 * collection; instructions that allocate must therefore not change visible
 * state before their last allocation can fail.
 */
#include "vm/vm.h"

#include "api/embed.h"
#include "api/state.h"
#include "compile/opcodes.h"
#include "core/ckd.h"
#include "front/lexer.h"
#include "vm/stdlib.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define MAX_FRAMES 100000

/* Operand counts as constants, for the dispatch macros. */
enum {
#define X(name, n) EC_NARGS_##name = n,
    EC_OPCODES(X)
#undef X
    EC_NARGS__END
};

/* Threaded dispatch (GCC and Clang): the hottest instructions jump straight
 * to the next instruction's handler through a table of label addresses;
 * the rest, and every instruction on other compilers, go through the
 * switch. Define EC_NO_THREADED_DISPATCH to always use the switch. */
#if (defined(__GNUC__) || defined(__clang__)) && !defined(EC_NO_THREADED_DISPATCH)
#  define EC_THREADED 1
#else
#  define EC_THREADED 0
#endif

/* Helpers of the interpreter loop that must stay inlined: it is compiled
 * twice (execute.inc), and GCC stops inlining functions with two callers. */
#if defined(__GNUC__) || defined(__clang__)
#  define EC_LOOP_INLINE static inline __attribute__((always_inline))
#else
#  define EC_LOOP_INLINE static inline
#endif

typedef struct ErrInfo {
    ec_Status status;
    char      msg[512];
} ErrInfo;

static void set_err(ErrInfo *E, ec_Status st, const char *fmt, ...) EC_PRINTF_LIKE(3, 4);
static void set_err(ErrInfo *E, ec_Status st, const char *fmt, ...) {
    va_list ap;
    E->status = st;
    va_start(ap, fmt);
    vsnprintf(E->msg, sizeof E->msg, fmt, ap);
    va_end(ap);
}

/* ---- integer helpers --------------------------------------------------------- */

static unsigned kind_bits(int k) {
    switch (k) {
    case K_I8: case K_U8: return 8;
    case K_I16: case K_U16: return 16;
    case K_I32: case K_U32: case K_CHAR: return 32;
    default: return 64;
    }
}

/* Wrap raw bits to the canonical form of kind k. */
static uint64_t wrap_bits(int k, uint64_t v) {
    unsigned b = kind_bits(k);
    if (b == 64) return v;
    if (ec_kind_is_signed(k)) {
        uint64_t m = (uint64_t)1 << (b - 1);
        v &= ((uint64_t)1 << b) - 1;
        return (v ^ m) - m;
    }
    return v & (((uint64_t)1 << b) - 1);
}

static int fits_signed(int k, int64_t v) {
    switch (k) {
    case K_I8: return v >= INT8_MIN && v <= INT8_MAX;
    case K_I16: return v >= INT16_MIN && v <= INT16_MAX;
    case K_I32: return v >= INT32_MIN && v <= INT32_MAX;
    default: return 1;
    }
}

static int fits_unsigned(int k, uint64_t v) {
    switch (k) {
    case K_U8: return v <= UINT8_MAX;
    case K_U16: return v <= UINT16_MAX;
    case K_U32: return v <= UINT32_MAX;
    default: return 1;
    }
}

static void val_str(ec_Value v, int k, char *buf, size_t n) {
    if (ec_kind_is_signed(k)) snprintf(buf, n, "%lld", (long long)v.i);
    else if (k == K_F32) snprintf(buf, n, "%g", (double)v.f32);
    else if (k == K_F64) snprintf(buf, n, "%g", v.f64);
    else snprintf(buf, n, "%llu", (unsigned long long)v.u);
}

static const char *op_symbol(int op) {
    switch (op) {
    case OP_ADD: return "+";
    case OP_SUB: return "-";
    case OP_MUL: return "*";
    case OP_DIV: return "/";
    case OP_MOD: return "%";
    case OP_SHL: return "<<";
    default: return "?";
    }
}

/* Checked arithmetic. Returns 0, or -1 with E set. */
static int arith(int op, int k, ec_Value a, ec_Value b, ec_Value *r, ErrInfo *E) {
    if (k == K_F64) {
        switch (op) {
        case OP_ADD: r->f64 = a.f64 + b.f64; break;
        case OP_SUB: r->f64 = a.f64 - b.f64; break;
        case OP_MUL: r->f64 = a.f64 * b.f64; break;
        default: r->f64 = a.f64 / b.f64; break;
        }
        return 0;
    }
    if (k == K_F32) {
        r->u = 0;
        switch (op) {
        case OP_ADD: r->f32 = a.f32 + b.f32; break;
        case OP_SUB: r->f32 = a.f32 - b.f32; break;
        case OP_MUL: r->f32 = a.f32 * b.f32; break;
        default: r->f32 = a.f32 / b.f32; break;
        }
        return 0;
    }
    if ((op == OP_DIV || op == OP_MOD) && b.u == 0) {
        set_err(E, EC_ERR_RUNTIME, "division by zero");
        return -1;
    }
    if (ec_kind_is_signed(k)) {
        int64_t x = a.i, y = b.i, res;
        int ovf;
        switch (op) {
        case OP_ADD: ovf = ec_ckd_add_i64(&res, x, y); break;
        case OP_SUB: ovf = ec_ckd_sub_i64(&res, x, y); break;
        case OP_MUL: ovf = ec_ckd_mul_i64(&res, x, y); break;
        case OP_DIV:
            ovf = x == INT64_MIN && y == -1;
            res = ovf ? 0 : x / y;
            break;
        default:
            ovf = 0;
            res = (x == INT64_MIN && y == -1) ? 0 : x % y;
            break;
        }
        if (ovf || !fits_signed(k, res)) goto overflow;
        r->i = res;
        return 0;
    } else {
        uint64_t x = a.u, y = b.u, res;
        int ovf = 0;
        switch (op) {
        case OP_ADD: res = x + y; ovf = res < x; break;
        case OP_SUB: res = x - y; ovf = x < y; break;
        case OP_MUL: res = x * y; ovf = x != 0 && res / x != y; break;
        case OP_DIV: res = x / y; break;
        default: res = x % y; break;
        }
        if (ovf || !fits_unsigned(k, res)) goto overflow;
        r->u = res;
        return 0;
    }
overflow : {
    char sa[32], sb[32];
    val_str(a, k, sa, sizeof sa);
    val_str(b, k, sb, sizeof sb);
    set_err(E, EC_ERR_RUNTIME, "integer overflow: %s %s %s does not fit in '%s'", sa,
            op_symbol(op), sb, ec_kind_name(k));
    return -1;
}
}

static void wrapping(int op, int k, ec_Value a, ec_Value b, ec_Value *r) {
    uint64_t res = op == OP_WADD ? a.u + b.u : op == OP_WSUB ? a.u - b.u : a.u * b.u;
    r->u = wrap_bits(k, res);
}

EC_LOOP_INLINE int shift(int op, int k, int ck, ec_Value a, ec_Value b, ec_Value *r,
                         ErrInfo *E) {
    unsigned bits = kind_bits(k);
    uint64_t n = b.u;
    if ((ec_kind_is_signed(ck) && b.i < 0) || n >= bits) {
        char sb[32];
        val_str(b, ck, sb, sizeof sb);
        set_err(E, EC_ERR_RUNTIME, "shift count %s is out of range for '%s'", sb,
                ec_kind_name(k));
        return -1;
    }
    if (op == OP_SHR) {
        r->u = ec_kind_is_signed(k) ? (uint64_t)(a.i >> n) : a.u >> n;
        return 0;
    }
    {
        uint64_t res = a.u << n;
        if (ec_kind_is_signed(k)) {
            uint64_t w = wrap_bits(k, res);
            if ((int64_t)w >> n != a.i) {
                char sa[32], sb[32];
                val_str(a, k, sa, sizeof sa);
                val_str(b, ck, sb, sizeof sb);
                set_err(E, EC_ERR_RUNTIME, "integer overflow: %s << %s does not fit in '%s'", sa,
                        sb, ec_kind_name(k));
                return -1;
            }
            r->u = w;
        } else {
            r->u = wrap_bits(k, res);
        }
    }
    return 0;
}

static int compare(int k, ec_Value a, ec_Value b) {
    switch (k) {
    case K_F32: return a.f32 < b.f32 ? -1 : a.f32 > b.f32 ? 1 : a.f32 == b.f32 ? 0 : 2;
    case K_F64: return a.f64 < b.f64 ? -1 : a.f64 > b.f64 ? 1 : a.f64 == b.f64 ? 0 : 2;
    case K_STR: return ec_str_cmp((const ec_String *)a.ref, (const ec_String *)b.ref);
    case K_REF: return a.ref == b.ref ? 0 : 2;
    default:
        if (ec_kind_is_signed(k)) return a.i < b.i ? -1 : a.i > b.i;
        return a.u < b.u ? -1 : a.u > b.u;
    }
}

/* Does `a cmp b` hold (cmp is OP_EQ..OP_GE) for kind k (not a struct)? */
static inline int compare_holds(int cmp, int k, ec_Value a, ec_Value b) {
    int c;
    if (k == K_I32 || k == K_I64) {
        int64_t x = a.i, y = b.i;
        return cmp == OP_LT ? x < y : cmp == OP_LE ? x <= y : cmp == OP_GT ? x > y
             : cmp == OP_GE ? x >= y : cmp == OP_EQ ? x == y : x != y;
    }
    if (k == K_F64) {
        /* C's operators give the same answers as compare() for NaN. */
        double x = a.f64, y = b.f64;
        return cmp == OP_LT ? x < y : cmp == OP_LE ? x <= y : cmp == OP_GT ? x > y
             : cmp == OP_GE ? x >= y : cmp == OP_EQ ? x == y : x != y;
    }
    if (k == K_STR && (cmp == OP_EQ || cmp == OP_NE))
        c = ec_str_eq((const ec_String *)a.ref, (const ec_String *)b.ref) ? 0 : 2;
    else
        c = compare(k, a, b);
    switch (cmp) {
    case OP_EQ: return c == 0;
    case OP_NE: return c != 0;
    case OP_LT: return c == -1;
    case OP_LE: return c == -1 || c == 0;
    case OP_GT: return c == 1;
    default: return c == 1 || c == 0;
    }
}

/* Checked conversion between kinds. */
EC_LOOP_INLINE int convert(int from, int to, ec_Value s, ec_Value *d, ErrInfo *E) {
    if (ec_kind_is_float(from)) {
        double x = from == K_F32 ? (double)s.f32 : s.f64;
        if (to == K_F64) {
            d->f64 = x;
            return 0;
        }
        if (to == K_F32) {
            d->u = 0;
            d->f32 = (float)x;
            return 0;
        }
        if (isnan(x)) {
            set_err(E, EC_ERR_RUNTIME, "cannot convert NaN to '%s'", ec_kind_name(to));
            return -1;
        }
        x = x < 0 ? ceil(x) : floor(x);
        if (ec_kind_is_signed(to)) {
            if (x < -9223372036854775808.0 || x >= 9223372036854775808.0 ||
                !fits_signed(to, (int64_t)x))
                goto range_f;
            d->i = (int64_t)x;
        } else {
            if (x < 0 || x >= 18446744073709551616.0 || !fits_unsigned(to, (uint64_t)x))
                goto range_f;
            d->u = (uint64_t)x;
        }
        return 0;
    range_f:
        set_err(E, EC_ERR_RUNTIME, "value %g is out of range for '%s'",
                from == K_F32 ? (double)s.f32 : s.f64, ec_kind_name(to));
        return -1;
    }
    /* integer, bool or char source */
    {
        int neg = ec_kind_is_signed(from) && s.i < 0;
        if (to == K_F64) {
            d->f64 = neg || ec_kind_is_signed(from) ? (double)s.i : (double)s.u;
            return 0;
        }
        if (to == K_F32) {
            d->u = 0;
            d->f32 = ec_kind_is_signed(from) ? (float)s.i : (float)s.u;
            return 0;
        }
        if (to == K_CHAR) {
            if (neg || s.u > 0x10FFFF || (s.u >= 0xD800 && s.u <= 0xDFFF)) {
                char sv[32];
                val_str(s, from, sv, sizeof sv);
                set_err(E, EC_ERR_RUNTIME, "%s is not a valid Unicode code point", sv);
                return -1;
            }
            d->u = s.u;
            return 0;
        }
        if (ec_kind_is_signed(to)) {
            if (neg ? !fits_signed(to, s.i) : (s.u > (uint64_t)INT64_MAX || !fits_signed(to, s.i)))
                goto range_i;
            d->i = s.i;
        } else {
            if (neg || !fits_unsigned(to, s.u)) goto range_i;
            d->u = s.u;
        }
        return 0;
    range_i : {
        char sv[32];
        val_str(s, from, sv, sizeof sv);
        set_err(E, EC_ERR_RUNTIME, "value %s does not fit in '%s'", sv, ec_kind_name(to));
        return -1;
    }
    }
}

static int check_index(ec_Value idx, int sgn, uint64_t len, int64_t *out, ErrInfo *E,
                       const char *what) {
    if (sgn ? (idx.i < 0 || (uint64_t)idx.i >= len) : idx.u >= len) {
        if (sgn)
            set_err(E, EC_ERR_RUNTIME, "index %lld is out of range for %s of length %llu",
                    (long long)idx.i, what, (unsigned long long)len);
        else
            set_err(E, EC_ERR_RUNTIME, "index %llu is out of range for %s of length %llu",
                    (unsigned long long)idx.u, what, (unsigned long long)len);
        return -1;
    }
    *out = sgn ? idx.i : (int64_t)idx.u;
    return 0;
}

/* ---- stacks ------------------------------------------------------------------------ */

static int ensure_stack(ec_State *S, size_t need) {
    size_t ncap;
    ec_Value *ns;
    if (need <= S->stack_cap) return 0;
    ncap = S->stack_cap ? S->stack_cap : 1024;
    while (ncap < need) ncap *= 2;
    ns = (ec_Value *)ec_mem_realloc_array(&S->alloc, S->stack, S->stack_cap, ncap, sizeof *ns);
    if (!ns) return -1;
    memset(ns + S->stack_cap, 0, (ncap - S->stack_cap) * sizeof *ns);
    S->stack = ns;
    S->stack_cap = ncap;
    return 0;
}

static ec_Frame *push_frame(ec_State *S) {
    if (S->nframes == S->frames_cap) {
        size_t ncap = S->frames_cap ? S->frames_cap * 2 : 64;
        ec_Frame *nf = (ec_Frame *)ec_mem_realloc_array(&S->alloc, S->frames, S->frames_cap, ncap,
                                                        sizeof *nf);
        if (!nf) return NULL;
        S->frames = nf;
        S->frames_cap = ncap;
    }
    return &S->frames[S->nframes++];
}

void ec_vm_free(ec_State *S) {
    ec_mem_free(&S->alloc, S->stack, S->stack_cap * sizeof *S->stack);
    ec_mem_free(&S->alloc, S->frames, S->frames_cap * sizeof *S->frames);
    EC_VEC_FREE(&S->alloc, &S->scratch);
    EC_VEC_FREE(&S->alloc, &S->debug_buf);
    EC_VEC_FREE(&S->alloc, &S->initq);
    S->stack = NULL;
    S->frames = NULL;
    S->stack_cap = S->frames_cap = S->nframes = 0;
}

#if defined(__GNUC__) || defined(__clang__)
#  define EC_NOINLINE __attribute__((noinline))
#else
#  define EC_NOINLINE
#endif

/* ---- heap helpers --------------------------------------------------------------------- */

/* A new empty map of the module's map type `mi`. Kept out of zinit, which
 * the interpreter loop inlines: a larger zinit slowed unrelated instructions. */
static EC_NOINLINE int zinit_map(ec_State *S, const ec_Module *M, uint32_t mi, ec_Value *d) {
    const ec_MapInfo *info = &M->maps[mi];
    ec_Map *o = ec_map_new(S, info, &M->layouts[info->entry_layout]);
    if (!o) return -1;
    d->ref = o;
    return 0;
}

/* "the default value of 'T.m' is used before it is computed": a struct
 * created before its file's top-level code reached the struct (spec 3.8.1). */
static void default_not_ready(const ec_Module *M, const char *name, ErrInfo *E) {
    set_err(E, EC_ERR_RUNTIME,
            "the default value of '%s' is used before it is computed (top-level code of "
            "'%s' runs in order)",
            name, M->file);
}

/* The module holding a default value (ec_DefSrc.mod). */
static const ec_Module *def_module(const ec_Module *M, int32_t mod) {
    return mod < 0 ? M : M->gmods[mod];
}

/* The struct member defaults of layout L (spec 3.8.1), stored at d. Slots
 * without one are left to zinit. Returns -2 with E set when a default value
 * has not been computed yet. Out of line, like zinit_map. */
static EC_NOINLINE int zinit_defs(const ec_Module *M, const ec_Layout *L, ec_Value *d,
                                  ErrInfo *E) {
    uint32_t i;
    for (i = 0; i < L->nslots; i++) {
        const ec_DefSrc *ds = &L->defs[i];
        if (ds->kind == EC_DEF_CONST) {
            d[i].u = ds->bits;
        } else if (ds->kind == EC_DEF_FUNC) {
            d[i].ref = (void *)ds->fn;
        } else if (ds->kind == EC_DEF_GLOBAL) {
            const ec_Module *dm = def_module(M, ds->mod);
            if (ds->slot >= dm->def_ready) {
                default_not_ready(dm, ds->name, E);
                return -2;
            }
            d[i] = dm->globals[ds->slot];
        }
    }
    return 0;
}

/* Fill in the starting value of layout L at d (already zeroed bits): empty
 * dynamic arrays and maps, non-zero enum defaults, and struct member
 * defaults. Returns -1 on OOM and -2 with E set when a default value has not
 * been computed yet. */
static int zinit_e(ec_State *S, const ec_Module *M, const ec_Layout *L, ec_Value *d,
                   ErrInfo *E) {
    uint32_t i;
    if (L->defs && zinit_defs(M, L, d, E) != 0) return -2;
    for (i = 0; i < L->nslots; i++) {
        if (L->defs && L->defs[i].kind != EC_DEF_NONE) continue;
        if (L->slots[i].kind == LK_DYN) {
            const ec_Layout *el = &M->layouts[L->slots[i].aux];
            ec_Dyn *o = ec_dyn_new(S, el->nslots, el);
            if (!o) return -1;
            d[i].ref = o;
        } else if (L->slots[i].kind == LK_ENUM) {
            d[i].i = (int32_t)L->slots[i].aux;
        } else if (L->slots[i].kind == LK_MAP) {
            if (zinit_map(S, M, L->slots[i].aux, &d[i]) != 0) return -1;
        }
    }
    return 0;
}

/* zinit_e for the instructions, which have an ErrInfo E: -1 is OOM, -2 an
 * error in E. */
#define zinit(S, M, L, d) zinit_e(S, M, L, d, &E)

/* "key K is not in the map", quoting the key. */
static void map_missing(ec_State *S, const ec_Map *m, ec_Value key, ErrInfo *E) {
    char k[48];
    ec_show_short(S, m->info->keydesc, &key, k, sizeof k);
    set_err(E, EC_ERR_RUNTIME, "key %s is not in the map", k);
}

/* The slots a pointer {obj, off} designates, or NULL with E set. */
static ec_Value *deref(const ec_Value *p, uint32_t n, ErrInfo *E) {
    ec_Dyn *d = (ec_Dyn *)p[0].ref;
    uint64_t off = (uint64_t)p[1].i;
    if (!d) {
        set_err(E, EC_ERR_RUNTIME, "null pointer dereference");
        return NULL;
    }
    if (off + n > (uint64_t)d->len * d->esz) {
        set_err(E, EC_ERR_RUNTIME, "%s", d->obj.chunk == EC_CHUNK_DEAD
                                             ? EC_ARENA_GONE
                                             : "pointer refers to an element that no longer "
                                               "exists (the dynamic array shrank)");
        return NULL;
    }
    return &d->data[off];
}

/* ---- maps (docs/DEFERRED_FEATURES.md) ------------------------------------------------ */

/* LDH and STH beyond an object's length: an array that shrank or a map whose
 * entries moved (arena chunks are worded by the caller). */
static const char *stale_message(const ec_Dyn *d) {
    return d->obj.chunk == EC_CHUNK_MOVED ? EC_MAP_MOVED
                                          : "index is out of range (the dynamic array changed "
                                            "size)";
}

enum { MAP_OK, MAP_FAIL, MAP_OOM, MAP_JUMP };

/* The map instructions, out of line: in the interpreter loop their code
 * slowed down unrelated instructions (by up to 14% for calls). `a` points
 * at the operands. Collects garbage first if an instruction may allocate,
 * as GC_CHECK does. Returns MAP_JUMP when MNEXT has no more keys. */
static EC_NOINLINE int map_exec(ec_State *S, int op, ec_Value *R, const int32_t *a,
                                ErrInfo *E, int *gc_tried) {
    if (op == OP_MPUT || op == OP_MCLR) {
        /* GC_CHECK in vm/execute.inc: these may allocate. */
        *gc_tried = 0;
        if (EC_GC_DUE(S)) {
            *gc_tried = S->gc_force;
            ec_gc_collect(S);
        }
    }
    switch (op) {
    case OP_MLEN:
        R[a[0]].i = ((const ec_Map *)R[a[1]].ref)->count;
        return MAP_OK;
    case OP_MREF: {
        const ec_Map *m = (const ec_Map *)R[a[1]].ref;
        int64_t e = ec_map_find(S, m, R[a[2]]);
        if (e < 0) {
            map_missing(S, m, R[a[2]], E);
            return MAP_FAIL;
        }
        R[a[0]].ref = m->ents;
        R[a[0] + 1].i = e * m->ents->esz + 1;
        return MAP_OK;
    }
    case OP_MPUT: {
        ec_Map *m = (ec_Map *)R[a[0]].ref;
        int added;
        int64_t e = ec_map_put(S, m, R[a[1]], &added);
        if (e == -2) {
            set_err(E, EC_ERR_RUNTIME, "map is too large");
            return MAP_FAIL;
        }
        if (e < 0) return MAP_OOM;
        memcpy(m->ents->data + (size_t)e * m->ents->esz + 1, &R[a[2]],
               (m->ents->esz - 1) * sizeof *R);
        return MAP_OK;
    }
    case OP_MHAS:
        R[a[0]].u = ec_map_find(S, (const ec_Map *)R[a[1]].ref, R[a[2]]) >= 0;
        return MAP_OK;
    case OP_MGET: {
        const ec_Map *m = (const ec_Map *)R[a[1]].ref;
        int64_t e = ec_map_find(S, m, R[a[2]]);
        if (e >= 0) {
            uint32_t n = m->ents->esz - 1;
            ec_Value *p = deref(&R[a[3]], n, E);
            if (!p) return MAP_FAIL;
            memmove(p, m->ents->data + (size_t)e * m->ents->esz + 1, n * sizeof *R);
        }
        R[a[0]].u = e >= 0;
        return MAP_OK;
    }
    case OP_MREM:
        R[a[0]].u = (uint64_t)ec_map_remove(S, (ec_Map *)R[a[1]].ref, R[a[2]]);
        return MAP_OK;
    case OP_MCLR:
        return ec_map_clear(S, (ec_Map *)R[a[0]].ref) != 0 ? MAP_OOM : MAP_OK;
    case OP_MITER:
        R[a[0]].u = ((const ec_Map *)R[a[1]].ref)->version;
        R[a[0] + 1].i = 0;
        return MAP_OK;
    case OP_MNEXT: {
        const ec_Map *m = (const ec_Map *)R[a[1]].ref;
        ec_Value *it = &R[a[2]];
        uint32_t e;
        if (m->version != (uint32_t)it[0].u) {
            set_err(E, EC_ERR_RUNTIME, "the map changed during the loop over it (keys were "
                                       "added or removed)");
            return MAP_FAIL;
        }
        e = ec_map_next(m, (uint32_t)it[1].i);
        if (e >= m->ents->len) return MAP_JUMP;
        R[a[0]] = m->ents->data[(size_t)e * m->ents->esz];
        it[1].i = (int64_t)e + 1;
        return MAP_OK;
    }
    default:
        set_err(E, EC_ERR_RUNTIME, "internal error: not a map instruction");
        return MAP_FAIL;
    }
}

/* ---- byte images (to_bytes, from_bytes; docs/SERIALIZATION.md) ---------------------- */

static unsigned cimage_width(char k) {
    switch (k) {
    case 'b': case 'a': case 'y': return 1;
    case 'h': case 't': return 2;
    case 'l': case 'U': case 'd': return 8;
    default: return 4; /* i u c e f */
    }
}

/* Store a field's value as little-endian bytes. */
static void ec_cimage_put(char k, ec_Value v, unsigned char *p) {
    uint64_t bits;
    unsigned n = cimage_width(k), i;
    if (k == 'f') {
        uint32_t b32;
        memcpy(&b32, &v.f32, 4);
        bits = b32;
    } else if (k == 'd') {
        memcpy(&bits, &v.f64, 8);
    } else {
        bits = v.u;
    }
    for (i = 0; i < n; i++) p[i] = (unsigned char)(bits >> (8 * i));
}

/* A field's value from little-endian bytes, normalized as the VM keeps it. */
static ec_Value ec_cimage_get(char k, const unsigned char *p) {
    ec_Value v;
    uint64_t bits = 0;
    unsigned n = cimage_width(k), i;
    for (i = 0; i < n; i++) bits |= (uint64_t)p[i] << (8 * i);
    v.u = 0;
    switch (k) {
    case 'a': v.i = (int8_t)bits; break;
    case 'h': v.i = (int16_t)bits; break;
    case 'i': case 'e': v.i = (int32_t)(uint32_t)bits; break;
    case 'f': {
        uint32_t b32 = (uint32_t)bits;
        memcpy(&v.f32, &b32, 4);
        break;
    }
    case 'd': memcpy(&v.f64, &bits, 8); break;
    default: v.u = bits; break; /* unsigned, bool, char, long */
    }
    return v;
}

/* May a field hold this decoded value? */
static int ec_cimage_valid(char k, ec_Value v, const ec_EnumInfo *en) {
    uint32_t i;
    switch (k) {
    case 'b': return v.u <= 1;
    case 'c': return v.u <= 0x10FFFF && (v.u < 0xD800 || v.u > 0xDFFF);
    case 'e':
        for (i = 0; i < en->count; i++)
            if (en->values[i] == v.i) return 1;
        return 0;
    default: return 1;
    }
}

/* ---- error reporting ----------------------------------------------------------------- */

static void frame_pos(const ec_Frame *f, uint32_t pc, uint32_t *line, uint32_t *col) {
    if (f->fn->ncode == 0) {
        *line = *col = 0;
        return;
    }
    if (pc >= f->fn->ncode) pc = f->fn->ncode - 1;
    *line = f->fn->lines[pc];
    *col = f->fn->cols[pc];
}

static void write_err(ec_State *S, const char *s, size_t n) {
    if (S->err && n) S->err(S->io_ud, s, n);
}

static int scratch_add(ec_State *S, const char *s, size_t n) {
    int err = 0;
    EC_VEC_RESERVE(&S->alloc, &S->scratch, S->scratch.count + n, &err);
    if (err) return -1;
    memcpy(S->scratch.items + S->scratch.count, s, n);
    S->scratch.count += n;
    return 0;
}

/* Append "    at fn (file:L:C)\n" for every active frame of this run to
 * S->scratch (long traces are abbreviated). `pc` is the innermost frame's. */
static int build_trace(ec_State *S, uint32_t pc) {
    char line[400];
    size_t i;
    uint32_t l, c;
    int n;
    for (i = S->nframes; i-- > 0;) {
        const ec_Frame *f = &S->frames[i];
        uint32_t fpc = (i + 1 == S->nframes) ? pc : (f->pc ? f->pc - 1 : 0);
        /* A caller that has not started yet: its module's initializers run first. */
        if (i + 1 != S->nframes && f->pc == 0) continue;
        if (i + 20 < S->nframes && i > 10) {
            if (i == S->nframes - 21) {
                n = snprintf(line, sizeof line, "    ... %u more frames ...\n",
                             (unsigned)(S->nframes - 31));
                if (scratch_add(S, line, n < 0 ? 0 : (size_t)n) != 0) return -1;
            }
            continue;
        }
        frame_pos(f, fpc, &l, &c);
        n = snprintf(line, sizeof line, "    at %s (%s:%u:%u)\n", ec_func_display_name(f->fn),
                     f->mod->file, (unsigned)l, (unsigned)c);
        if (n < 0) n = 0;
        if ((size_t)n >= sizeof line) n = (int)sizeof line - 1;
        if (scratch_add(S, line, (size_t)n) != 0) return -1;
    }
    return 0;
}

/* Report an uncaught error: a diagnostic for the host, plus the message and
 * the trace on the error sink. */
static void report(ec_State *S, ec_Status st, int code, const char *file, uint32_t l, uint32_t c,
                   const char *msg, size_t msglen, const char *trace, size_t tracelen) {
    char head[700];
    int n;
    ec_set_last_error(S, st, file, l, c, msg, msglen, code, trace, tracelen);
    if (msglen > 500) msglen = 500;
    ec_diag_add(&S->diags, EC_SEV_ERROR, file, l, c, 0, 0, "%.*s", (int)msglen, msg);
    n = snprintf(head, sizeof head, "%s:%u:%u: error: %.*s\n", file, (unsigned)l, (unsigned)c,
                 (int)msglen, msg);
    write_err(S, head, n < 0 ? 0 : ((size_t)n < sizeof head ? (size_t)n : sizeof head - 1));
    write_err(S, trace, tracelen);
}

/* The origin "file:L:C" of a thrown error, from the first line of its trace
 * ("    at fn (file:L:C)"). The error may have been rethrown since, so the
 * trace is the only reliable record of where it was raised. */
EC_LOOP_INLINE int trace_origin(const char *t, size_t n, char *file, size_t fn, uint32_t *l,
                        uint32_t *c) {
    size_t e = 0, open, i, colon2, colon1;
    unsigned long lv = 0, cv = 0;
    while (e < n && t[e] != '\n') e++;
    if (e == 0 || t[e - 1] != ')') return 0;
    open = e - 1;
    while (open > 0 && t[open] != '(') open--;
    if (t[open] != '(') return 0;
    colon2 = e - 1;
    while (colon2 > open && t[colon2] != ':') colon2--;
    colon1 = colon2 ? colon2 - 1 : 0;
    while (colon1 > open && t[colon1] != ':') colon1--;
    if (colon1 <= open + 1 || colon2 <= colon1 + 1) return 0;
    for (i = colon1 + 1; i < colon2; i++) {
        if (t[i] < '0' || t[i] > '9') return 0;
        lv = lv * 10 + (unsigned long)(t[i] - '0');
        if (lv > 0xFFFFFFFFul) return 0;
    }
    for (i = colon2 + 1; i < e - 1; i++) {
        if (t[i] < '0' || t[i] > '9') return 0;
        cv = cv * 10 + (unsigned long)(t[i] - '0');
        if (cv > 0xFFFFFFFFul) return 0;
    }
    if (colon1 - open - 1 >= fn) return 0;
    memcpy(file, t + open + 1, colon1 - open - 1);
    file[colon1 - open - 1] = '\0';
    *l = (uint32_t)lv;
    *c = (uint32_t)cv;
    return 1;
}

static const ec_Handler *find_handler(const ec_Func *fn, uint32_t pc) {
    const ec_Handler *best = NULL;
    uint32_t i;
    for (i = 0; i < fn->nhandlers; i++) {
        const ec_Handler *h = &fn->handlers[i];
        if (pc >= h->start && pc < h->end && (!best || h->depth > best->depth)) best = h;
    }
    return best;
}

/* ---- the debug hook ------------------------------------------------------------------- */

static ec_DebugAction call_hook(ec_State *S, ec_DebugInfo *info, ec_Frame *fr, uint32_t pc) {
    ec_DebugAction act;
    frame_pos(fr, pc, &info->line, &info->col);
    info->file = fr->mod->file;
    info->function = fr->fn->name;
    info->depth = S->nframes;
    fr->pc = pc; /* for ec_debug_frame; callers' pcs are their resume points */
    S->in_hook = 1;
    act = S->debug_hook(S, info, S->debug_ud);
    S->in_hook = 0;
    return act;
}

/* The top frame is about to run the instruction at pc: report a line event
 * if it starts a line, or a return event if a call just returned to it
 * (see ec_DebugEvent in easyc.h). */
static ec_DebugAction debug_line(ec_State *S, ec_Frame *fr, uint32_t pc) {
    size_t fi = S->nframes - 1;
    uint32_t line = pc < fr->fn->ncode ? fr->fn->lines[pc] : 0;
    int event = 0;
    ec_DebugInfo info;
    if (line && (line != fr->dline || (fi == S->debug_frame && pc < S->debug_pc)))
        event = EC_DEBUG_LINE;
    else if (S->debug_frame != (size_t)-1 && fi < S->debug_frame)
        event = EC_DEBUG_RETURN;
    if (S->debug_resume) {
        S->debug_resume = 0; /* reported before the run paused */
        event = 0;
    }
    S->debug_frame = fi;
    S->debug_pc = pc;
    if (line) fr->dline = line;
    if (!event || S->in_hook) return EC_DEBUG_CONTINUE;
    memset(&info, 0, sizeof info);
    info.event = (ec_DebugEvent)event;
    return call_hook(S, &info, fr, pc);
}

/* Will a catch block of an active frame handle an error raised at pc? */
static int will_catch(const ec_State *S, uint32_t pc) {
    size_t i = S->nframes;
    while (i-- > 0) {
        const ec_Frame *f = &S->frames[i];
        uint32_t fpc, k;
        if (i + 1 == S->nframes) fpc = pc;
        else if (f->pc) fpc = f->pc - 1;
        else continue; /* has not started */
        for (k = 0; k < f->fn->nhandlers; k++) {
            const ec_Handler *h = &f->fn->handlers[k];
            if (h->catches && fpc >= h->start && fpc < h->end) return 1;
        }
    }
    return 0;
}

static ec_DebugAction debug_error(ec_State *S, ec_Frame *fr, uint32_t pc, const ec_Value *errv) {
    const ec_String *m = (const ec_String *)errv[0].ref;
    char msg[EC_NATIVE_MSG_MAX];
    size_t n = m ? ec_str_len(m) : 0;
    ec_DebugInfo info;
    if (S->in_hook) return EC_DEBUG_CONTINUE;
    if (n >= sizeof msg) n = sizeof msg - 1;
    if (n) memcpy(msg, ec_str_data(m), n);
    msg[n] = '\0';
    memset(&info, 0, sizeof info);
    info.event = EC_DEBUG_ERROR;
    info.message = msg;
    info.code = (int)errv[1].i;
    info.caught = will_catch(S, pc);
    return call_hook(S, &info, fr, pc);
}

/* ---- the interpreter ------------------------------------------------------------------- */

static ec_Status execute(ec_State *S, size_t entry_depth, ec_Value *results,
                         uint32_t nresults);

/* Queue the initializers of m and of the files it imports that have not run
 * (spec 9: a file's initializers run after those of the files it imports;
 * in a cycle, the file reached first runs last). Appends them to S->initq in
 * the order they must run. */
static int queue_inits(ec_State *S, ec_Module *m, size_t depth) {
    uint32_t i;
    int err = 0;
    m->init_state = EC_INIT_QUEUED;
    m->init_depth = depth;
    for (i = 0; i < m->ndeps; i++) {
        if (m->deps[i]->init_state == EC_INIT_NONE && queue_inits(S, m->deps[i], depth) != 0)
            return -1;
    }
    EC_VEC_PUSH(&S->alloc, &S->initq, m, &err);
    return err ? -1 : 0;
}

/* A run that queued initializers failed: those that did not finish run
 * again next time. */
static void unqueue_inits(ec_State *S, size_t depth) {
    ec_Module *m;
    for (m = S->modules; m; m = m->next) {
        if ((m->init_state == EC_INIT_QUEUED || m->init_state == EC_INIT_RUNNING) &&
            m->init_depth == depth)
            m->init_state = EC_INIT_NONE;
    }
}

ec_Status ec_vm_run(ec_State *S, ec_Module *M, uint32_t func, const ec_Value *args,
                    uint32_t nargs, ec_Value *results, uint32_t nresults) {
    size_t entry_depth = S->nframes;
    size_t base0 = entry_depth ? S->frames[entry_depth - 1].base +
                                     S->frames[entry_depth - 1].fn->frame_size
                               : 0;
    const ec_Func *fn = &M->funcs[func];
    size_t need, i, base;
    ec_Frame *fr;
    ec_Status st;

    if (entry_depth == 0) {
        /* a top-level run */
        S->has_error = 0;
        S->budget = S->instruction_limit;
        S->debug_frame = (size_t)-1;
    }
    S->nested_err = 0;
    S->nested_status = EC_OK;
    S->initq.count = 0;
    if (M->init_state == EC_INIT_NONE && (int32_t)func != M->init_index &&
        queue_inits(S, M, entry_depth) != 0) {
        unqueue_inits(S, entry_depth);
        return EC_ERR_MEMORY;
    }
    need = base0 + fn->frame_size + nargs + 1;
    for (i = 0; i < S->initq.count; i++) {
        const ec_Module *m = S->initq.items[i];
        need += m->funcs[m->init_index].frame_size;
    }
    if (ensure_stack(S, need) != 0) {
        unqueue_inits(S, entry_depth);
        return EC_ERR_MEMORY;
    }
    fr = push_frame(S);
    if (!fr) {
        unqueue_inits(S, entry_depth);
        return EC_ERR_MEMORY;
    }
    fr->mod = M;
    fr->fn = fn;
    fr->pc = 0;
    fr->dline = 0;
    fr->base = base0;
    if (nargs) memcpy(S->stack + base0, args, nargs * sizeof *S->stack);
    /* The initializers run first, each in a frame above the next: the last
     * pushed runs first, and when the bottom one returns the function starts
     * (its pc is 0). */
    base = base0 + fn->frame_size;
    for (i = S->initq.count; i-- > 0;) {
        ec_Module *m = S->initq.items[i];
        fr = push_frame(S);
        if (!fr) {
            S->nframes = entry_depth;
            unqueue_inits(S, entry_depth);
            return EC_ERR_MEMORY;
        }
        fr->mod = m;
        fr->fn = &m->funcs[m->init_index];
        fr->pc = 0;
        fr->dline = 0;
        fr->base = base;
        base += fr->fn->frame_size;
    }
    S->initq.count = 0;
    st = execute(S, entry_depth, results, nresults);
    if (st != EC_OK && st != EC_YIELD) unqueue_inits(S, entry_depth);
    return st;
}

ec_Status ec_vm_init(ec_State *S, ec_Module *M) {
    size_t entry_depth = S->nframes, need, i, base;
    ec_Status st;
    if (M->init_state != EC_INIT_NONE) return EC_OK;
    base = entry_depth ? S->frames[entry_depth - 1].base +
                             S->frames[entry_depth - 1].fn->frame_size
                       : 0;
    if (entry_depth == 0) {
        S->has_error = 0;
        S->budget = S->instruction_limit;
        S->debug_frame = (size_t)-1;
    }
    S->nested_err = 0;
    S->nested_status = EC_OK;
    S->initq.count = 0;
    if (queue_inits(S, M, entry_depth) != 0) {
        unqueue_inits(S, entry_depth);
        return EC_ERR_MEMORY;
    }
    need = base + 1;
    for (i = 0; i < S->initq.count; i++) {
        const ec_Module *m = S->initq.items[i];
        need += m->funcs[m->init_index].frame_size;
    }
    if (ensure_stack(S, need) != 0) {
        unqueue_inits(S, entry_depth);
        return EC_ERR_MEMORY;
    }
    /* M runs last, so its frame is at the bottom. */
    for (i = S->initq.count; i-- > 0;) {
        ec_Module *m = S->initq.items[i];
        ec_Frame *fr = push_frame(S);
        if (!fr) {
            S->nframes = entry_depth;
            unqueue_inits(S, entry_depth);
            return EC_ERR_MEMORY;
        }
        fr->mod = m;
        fr->fn = &m->funcs[m->init_index];
        fr->pc = 0;
        fr->dline = 0;
        fr->base = base;
        base += fr->fn->frame_size;
    }
    S->initq.count = 0;
    st = execute(S, entry_depth, NULL, 0);
    if (st != EC_OK && st != EC_YIELD) unqueue_inits(S, entry_depth);
    return st;
}

void ec_vm_cancel(ec_State *S) {
    S->nframes = 0;
    unqueue_inits(S, 0);
}

ec_Status ec_vm_resume(ec_State *S, ec_Value *results, uint32_t nresults) {
    ec_Status st;
    if (!S->nframes) return EC_ERR_ARG;
    S->has_error = 0;
    S->budget = S->instruction_limit;
    st = execute(S, 0, results, nresults);
    if (st != EC_OK && st != EC_YIELD) unqueue_inits(S, 0);
    return st;
}

static ec_Status execute_fast(ec_State *S, size_t entry_depth, ec_Value *results,
                              uint32_t nresults);
/* Cold: keeps it out of the way of the fast copy in the code layout. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((cold))
#endif
static ec_Status execute_debug(ec_State *S, size_t entry_depth, ec_Value *results,
                               uint32_t nresults);

/* Run from the top frame's saved pc until the frame at entry_depth returns:
 * with debug events if a hook is set (when it is set or removed during a
 * run, the change applies to runs that start or resume later). */
static ec_Status execute(ec_State *S, size_t entry_depth, ec_Value *results,
                         uint32_t nresults) {
    if (S->debug_hook) return execute_debug(S, entry_depth, results, nresults);
    return execute_fast(S, entry_depth, results, nresults);
}

#define EXEC_NAME     execute_fast
#define EXEC_DEBUG    0
#define EXEC_THREADED EC_THREADED
#include "vm/execute.inc"
#undef EXEC_NAME
#undef EXEC_DEBUG
#undef EXEC_THREADED

/* The debug copy uses the switch: simpler, and speed matters less there. */
#define EXEC_NAME     execute_debug
#define EXEC_DEBUG    1
#define EXEC_THREADED 0
#include "vm/execute.inc"
#undef EXEC_NAME
#undef EXEC_DEBUG
#undef EXEC_THREADED
