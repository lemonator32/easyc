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

static int shift(int op, int k, int ck, ec_Value a, ec_Value b, ec_Value *r, ErrInfo *E) {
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
static int convert(int from, int to, ec_Value s, ec_Value *d, ErrInfo *E) {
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
    EC_VEC_FREE(&S->alloc, &S->initq);
    S->stack = NULL;
    S->frames = NULL;
    S->stack_cap = S->frames_cap = S->nframes = 0;
}

/* ---- heap helpers --------------------------------------------------------------------- */

/* Fill in the zero value of layout L at d (already zeroed bits): empty
 * dynamic arrays and non-zero enum defaults. Returns -1 on OOM. */
static int zinit(ec_State *S, const ec_Module *M, const ec_Layout *L, ec_Value *d) {
    uint32_t i;
    for (i = 0; i < L->nslots; i++) {
        if (L->slots[i].kind == LK_DYN) {
            const ec_Layout *el = &M->layouts[L->slots[i].aux];
            ec_Dyn *o = ec_dyn_new(S, el->nslots, el);
            if (!o) return -1;
            d[i].ref = o;
        } else if (L->slots[i].kind == LK_ENUM) {
            d[i].i = (int32_t)L->slots[i].aux;
        }
    }
    return 0;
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
        set_err(E, EC_ERR_RUNTIME, "pointer refers to an element that no longer exists (the "
                                   "dynamic array shrank)");
        return NULL;
    }
    return &d->data[off];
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
        n = snprintf(line, sizeof line, "    at %s (%s:%u:%u)\n", f->fn->name, f->mod->file,
                     (unsigned)l, (unsigned)c);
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
static int trace_origin(const char *t, size_t n, char *file, size_t fn, uint32_t *l,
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

#if EC_THREADED
/* Label addresses (&&label, goto *) and the table's overriding designated
 * initializers are GNU C. */
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wpedantic"
#  if defined(__clang__)
#    pragma GCC diagnostic ignored "-Winitializer-overrides"
#  else
#    pragma GCC diagnostic ignored "-Woverride-init"
#  endif
#endif

/* Run from the top frame's saved pc until the frame at entry_depth returns. */
static ec_Status execute(ec_State *S, size_t entry_depth, ec_Value *results,
                         uint32_t nresults) {
    ErrInfo E;
    ec_Frame *fr = &S->frames[S->nframes - 1];
    const int32_t *code = fr->fn->code;
    ec_Value *R = S->stack + fr->base;
    ec_Value errv[3];
    const char *ofile = "?";
    uint32_t oline = 0, ocol = 0;
    uint32_t pc = fr->pc;
    const int nested = entry_depth > 0; /* started by a native function */
    int gc_tried = 0;
    int errcode = -1; /* code of the next runtime error (natives choose theirs) */

    E.status = EC_OK;
    E.msg[0] = '\0';

#define A(i) code[pc + 1 + (i)]
#define REG(i) R[A(i)]
#define FAIL() goto fail
/* The budget is shared by nested runs and stays at 0 once exhausted. */
#define TICK()                                                                              \
    do {                                                                                    \
        if (S->interrupted) {                                                               \
            if (!nested) S->interrupted = 0;                                                \
            set_err(&E, EC_ERR_LIMIT, "execution interrupted");                             \
            FAIL();                                                                         \
        }                                                                                   \
        if (S->instruction_limit && (S->budget == 0 || --S->budget == 0)) goto limit;       \
    } while (0)
/* A function of a file in an import cycle may run before that file's
 * initializers have started (spec 9): its globals cannot be used yet. */
#define GLOBALS_READY()                                                                     \
    do {                                                                                    \
        if (fr->mod->init_state < EC_INIT_RUNNING) {                                        \
            set_err(&E, EC_ERR_RUNTIME,                                                     \
                    "a global of '%s' is used before that file is initialized (circular "   \
                    "imports)",                                                             \
                    fr->mod->file);                                                         \
            FAIL();                                                                         \
        }                                                                                   \
    } while (0)
#define GC_CHECK()                                                                          \
    do {                                                                                    \
        gc_tried = 0;                                                                       \
        if (EC_GC_DUE(S)) {                                                                 \
            gc_tried = S->gc_force;                                                         \
            ec_gc_collect(S);                                                               \
        }                                                                                   \
    } while (0)

#if EC_THREADED
    static const void *const hot[OP__COUNT] = {
        [0 ... OP__COUNT - 1] = &&dispatch_switch,
        [OP_MOV] = &&op_mov, [OP_LOADI] = &&op_loadi, [OP_LDF] = &&op_ldf,
        [OP_STF] = &&op_stf, [OP_LDH] = &&op_ldh_sth, [OP_STH] = &&op_ldh_sth,
        [OP_IDX] = &&op_idx, [OP_DIDX] = &&op_didx, [OP_SIDXS] = &&op_sidxs,
        [OP_ADD] = &&op_arith, [OP_SUB] = &&op_arith, [OP_MUL] = &&op_arith,
        [OP_ADDI] = &&op_addi, [OP_SUBI] = &&op_addi,
        [OP_JCMP] = &&op_jcmp, [OP_JCMPI] = &&op_jcmp, [OP_JMP] = &&op_jmp,
        [OP_JT] = &&op_jt_jf, [OP_JF] = &&op_jt_jf, [OP_CONV] = &&op_conv,
        [OP_CALL] = &&op_call, [OP_CALLI] = &&op_call, [OP_RET] = &&op_ret,
        [OP_EQ] = &&op_cmp, [OP_NE] = &&op_cmp, [OP_LT] = &&op_cmp,
        [OP_LE] = &&op_cmp, [OP_GT] = &&op_cmp, [OP_GE] = &&op_cmp,
    };
#  define DISPATCH()                                                                        \
        do {                                                                                \
            op = code[pc];                                                                  \
            goto *hot[op];                                                                  \
        } while (0)
#  define HOT(label) label:
#else
#  define DISPATCH() continue
#  define HOT(label)
#endif
/* End the handler of instruction `name`: go to the next instruction. A
 * plain block, not do-while: without threading, DISPATCH's `continue` must
 * reach the loop. (So never use it as the body of an unbraced if/else.) */
#define NEXT(name)                                                                          \
    {                                                                                       \
        pc += 1u + EC_NARGS_##name;                                                         \
        DISPATCH();                                                                         \
    }

    for (;;) {
        int32_t op;
    next_instr:
        op = code[pc];
#if EC_THREADED
    dispatch_switch:
#endif
        switch (op) {
        case OP_NOP:
            break;
        case OP_MOV: HOT(op_mov)
            REG(0) = REG(1);
            NEXT(MOV);
        case OP_MOVN:
            memmove(&R[A(0)], &R[A(1)], (size_t)A(2) * sizeof *R);
            break;
        case OP_LOADI: HOT(op_loadi)
            REG(0).u = (uint64_t)(uint32_t)A(1) | ((uint64_t)(uint32_t)A(2) << 32);
            NEXT(LOADI);
        case OP_LOADS:
            REG(0).ref = fr->mod->strings[A(1)];
            break;
        case OP_ZERO:
            memset(&R[A(0)], 0, (size_t)A(1) * sizeof *R);
            break;
        case OP_ZINIT: {
            const ec_Layout *L = &fr->mod->layouts[A(1)];
            GC_CHECK();
            memset(&REG(0), 0, L->nslots * sizeof *R);
            if (zinit(S, fr->mod, L, &REG(0)) != 0) goto oom;
            break;
        }
        case OP_GLD:
            GLOBALS_READY();
            memcpy(&R[A(0)], &fr->mod->globals[A(1)], (size_t)A(2) * sizeof *R);
            break;
        case OP_GST:
            GLOBALS_READY();
            memcpy(&fr->mod->globals[A(0)], &R[A(1)], (size_t)A(2) * sizeof *R);
            break;
        case OP_LDGOBJ: {
            const ec_Module *m = fr->mod->gmods[A(1)];
            if (m->init_state < EC_INIT_RUNNING) {
                const ec_String *name = fr->mod->strings[A(2)];
                set_err(&E, EC_ERR_RUNTIME,
                        "global '%.*s' of '%s' is used before that file is initialized "
                        "(circular imports)",
                        (int)ec_str_len(name), ec_str_data(name), m->file);
                FAIL();
            }
            REG(0).ref = m->gobj;
            break;
        }
        case OP_INIT:
            ((ec_Module *)fr->mod)->init_state = EC_INIT_RUNNING;
            break;
        case OP_LDF: HOT(op_ldf)
            if (A(3) == 1) R[A(0)] = R[A(1) + REG(2).i];
            else memmove(&R[A(0)], &R[A(1) + REG(2).i], (size_t)A(3) * sizeof *R);
            NEXT(LDF);
        case OP_STF: HOT(op_stf)
            if (A(3) == 1) R[A(0) + REG(1).i] = R[A(2)];
            else memmove(&R[A(0) + REG(1).i], &R[A(2)], (size_t)A(3) * sizeof *R);
            NEXT(STF);
        case OP_LDG:
            GLOBALS_READY();
            memcpy(&R[A(0)], &fr->mod->globals[A(1) + REG(2).i], (size_t)A(3) * sizeof *R);
            break;
        case OP_STG:
            GLOBALS_READY();
            memcpy(&fr->mod->globals[A(0) + REG(1).i], &R[A(2)], (size_t)A(3) * sizeof *R);
            break;
        case OP_LDH: case OP_STH: HOT(op_ldh_sth) {
            int ld = op == OP_LDH;
            ec_Dyn *d = (ec_Dyn *)(ld ? REG(1) : REG(0)).ref;
            int32_t cofs = ld ? A(2) : A(1), offr = ld ? A(3) : A(2), n = A(4);
            uint64_t off = (uint64_t)cofs + (offr >= 0 ? (uint64_t)R[offr].i : 0);
            if (!d) {
                set_err(&E, EC_ERR_RUNTIME, "null pointer dereference");
                FAIL();
            }
            if (off + (uint64_t)n > (uint64_t)d->len * d->esz) {
                set_err(&E, EC_ERR_RUNTIME, "index is out of range (the dynamic array "
                                            "changed size)");
                FAIL();
            }
            if (n == 1) {
                if (ld) REG(0) = d->data[off];
                else d->data[off] = REG(3);
            } else if (ld) {
                memmove(&REG(0), &d->data[off], (size_t)n * sizeof *R);
            } else {
                memmove(&d->data[off], &REG(3), (size_t)n * sizeof *R);
            }
            NEXT(LDH); /* LDH and STH have the same operand count */
        }
        case OP_IDX: HOT(op_idx) {
            int64_t i;
            if (check_index(REG(1), A(4), (uint64_t)A(2), &i, &E, "an array") != 0) FAIL();
            i *= A(3);
            REG(0).i = A(5) ? REG(0).i + i : i;
            NEXT(IDX);
        }
        case OP_DIDX: HOT(op_didx) {
            const ec_Dyn *d = (const ec_Dyn *)REG(1).ref;
            int64_t i;
            if (check_index(REG(2), A(4), d ? d->len : 0, &i, &E, "a dynamic array") != 0)
                FAIL();
            REG(0).i = i * A(3);
            NEXT(DIDX);
        }
        case OP_SIDXS: HOT(op_sidxs) {
            const ec_Value *sv = &REG(1);
            int64_t i;
            if (check_index(REG(2), A(4), (uint64_t)sv[2].i, &i, &E, "a slice") != 0) FAIL();
            REG(0).i = sv[1].i + i * A(3);
            NEXT(SIDXS);
        }
        case OP_ADD: case OP_SUB: case OP_MUL: HOT(op_arith) {
            /* Fast paths for the common kinds; arith() handles the rest and
             * reports overflow. */
            int k = A(3);
            if (k == K_I32) {
                /* int32 operands are kept sign-extended: the exact result
                 * fits in 64 bits. */
                int64_t x = REG(1).i, y = REG(2).i;
                int64_t r = op == OP_ADD ? x + y : op == OP_SUB ? x - y : x * y;
                if (r >= INT32_MIN && r <= INT32_MAX) {
                    REG(0).i = r;
                    NEXT(ADD);
                }
            } else if (k == K_I64) {
                int64_t r;
                int ovf = op == OP_ADD   ? ec_ckd_add_i64(&r, REG(1).i, REG(2).i)
                          : op == OP_SUB ? ec_ckd_sub_i64(&r, REG(1).i, REG(2).i)
                                         : ec_ckd_mul_i64(&r, REG(1).i, REG(2).i);
                if (!ovf) {
                    REG(0).i = r;
                    NEXT(ADD);
                }
            } else if (k == K_F64) {
                double x = REG(1).f64, y = REG(2).f64;
                REG(0).f64 = op == OP_ADD ? x + y : op == OP_SUB ? x - y : x * y;
                NEXT(ADD);
            }
        }
        /* fallthrough */
        case OP_DIV: case OP_MOD: {
            ec_Value r;
            if (arith(op, A(3), REG(1), REG(2), &r, &E) != 0) FAIL();
            REG(0) = r;
            break;
        }
        case OP_WADD: case OP_WSUB: case OP_WMUL: {
            ec_Value r;
            wrapping(op, A(3), REG(1), REG(2), &r);
            REG(0) = r;
            break;
        }
        case OP_BAND: REG(0).u = REG(1).u & REG(2).u; break;
        case OP_BOR: REG(0).u = REG(1).u | REG(2).u; break;
        case OP_BXOR: REG(0).u = REG(1).u ^ REG(2).u; break;
        case OP_SHL: case OP_SHR: {
            ec_Value r;
            if (shift(op, A(3), A(4), REG(1), REG(2), &r, &E) != 0) FAIL();
            REG(0) = r;
            break;
        }
        case OP_NEG: {
            int k = A(2);
            ec_Value a = REG(1), r;
            if (k == K_F64) r.f64 = -a.f64;
            else if (k == K_F32) {
                r.u = 0;
                r.f32 = -a.f32;
            } else {
                if (a.i == INT64_MIN || !fits_signed(k, -a.i)) {
                    char sa[32];
                    val_str(a, k, sa, sizeof sa);
                    set_err(&E, EC_ERR_RUNTIME, "integer overflow: -(%s) does not fit in '%s'",
                            sa, ec_kind_name(k));
                    FAIL();
                }
                r.i = -a.i;
            }
            REG(0) = r;
            break;
        }
        case OP_ABS: {
            int k = A(2);
            ec_Value a = REG(1), r;
            if (k == K_F64) r.f64 = fabs(a.f64);
            else if (k == K_F32) {
                r.u = 0;
                r.f32 = fabsf(a.f32);
            } else if (!ec_kind_is_signed(k) || a.i >= 0) {
                r = a;
            } else {
                if (a.i == INT64_MIN || !fits_signed(k, -a.i)) {
                    char sa[32];
                    val_str(a, k, sa, sizeof sa);
                    set_err(&E, EC_ERR_RUNTIME, "integer overflow: abs(%s) does not fit in '%s'",
                            sa, ec_kind_name(k));
                    FAIL();
                }
                r.i = -a.i;
            }
            REG(0) = r;
            break;
        }
        case OP_MIN: case OP_MAX: {
            int c = compare(A(3), REG(1), REG(2));
            ec_Value r = op == OP_MIN ? (c == 1 ? REG(2) : REG(1)) : (c == -1 ? REG(2) : REG(1));
            REG(0) = r;
            break;
        }
        case OP_BNOT:
            REG(0).u = wrap_bits(A(2), ~REG(1).u);
            break;
        case OP_NOT:
            REG(0).u = !REG(1).u;
            break;
        case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE: HOT(op_cmp)
            REG(0).u = (uint64_t)compare_holds(op, A(3), REG(1), REG(2));
            NEXT(EQ);
        case OP_JCMP: case OP_JCMPI: HOT(op_jcmp) {
            ec_Value b;
            if (op == OP_JCMPI) b.i = A(2); /* sign-extended; never negative for unsigned k */
            else b = REG(2);
            if (compare_holds(A(0), A(3), REG(1), b) != A(4)) {
                if ((uint32_t)A(5) <= pc) TICK();
                pc = (uint32_t)A(5);
                DISPATCH();
            }
            NEXT(JCMP);
        }
        case OP_ADDI: case OP_SUBI: HOT(op_addi) {
            int k = A(3);
            int64_t x = REG(1).i, y = A(2), r;
            if (k == K_I32) {
                r = op == OP_ADDI ? x + y : x - y;
                if (r >= INT32_MIN && r <= INT32_MAX) {
                    REG(0).i = r;
                    NEXT(ADDI);
                }
            } else if (!(op == OP_ADDI ? ec_ckd_add_i64(&r, x, y) : ec_ckd_sub_i64(&r, x, y))) {
                REG(0).i = r;
                NEXT(ADDI);
            }
            {
                ec_Value a = REG(1), bv, rv;
                bv.i = y;
                /* Overflow: the same message as ADD and SUB. */
                if (arith(op == OP_ADDI ? OP_ADD : OP_SUB, k, a, bv, &rv, &E) != 0) FAIL();
                REG(0) = rv;
            }
            NEXT(ADDI);
        }
        case OP_EQN: case OP_NEN: {
            const ec_Layout *L = &fr->mod->layouts[A(3)];
            const ec_Value *a = &REG(1), *b = &REG(2);
            uint32_t i;
            int eq = 1;
            for (i = 0; i < L->nslots && eq; i++) {
                switch (L->slots[i].kind) {
                case LK_F32: eq = a[i].f32 == b[i].f32; break;
                case LK_F64: eq = a[i].f64 == b[i].f64; break;
                case LK_STR: eq = ec_str_eq((const ec_String *)a[i].ref,
                                            (const ec_String *)b[i].ref);
                    break;
                default: eq = a[i].u == b[i].u; break;
                }
            }
            REG(0).u = op == OP_EQN ? eq : !eq;
            break;
        }
        case OP_CONV: HOT(op_conv) {
            ec_Value r;
            if (convert(A(2), A(3), REG(1), &r, &E) != 0) FAIL();
            REG(0) = r;
            NEXT(CONV);
        }
        case OP_TOENUM: {
            const ec_EnumInfo *en = &fr->mod->enums[A(2)];
            int64_t v = REG(1).i;
            uint32_t i;
            for (i = 0; i < en->count; i++)
                if (en->values[i] == v) break;
            if (i == en->count) {
                set_err(&E, EC_ERR_RUNTIME, "%lld is not a value of enum '%s'", (long long)v,
                        en->name);
                FAIL();
            }
            REG(0).i = v;
            break;
        }
        case OP_JMP: HOT(op_jmp)
            if ((uint32_t)A(0) <= pc) TICK();
            pc = (uint32_t)A(0);
            DISPATCH();
        case OP_JT: case OP_JF: HOT(op_jt_jf)
            if ((REG(0).u != 0) == (op == OP_JT)) {
                if ((uint32_t)A(1) <= pc) TICK();
                pc = (uint32_t)A(1);
                DISPATCH();
            }
            NEXT(JT);
        case OP_CALL: case OP_CALLI: HOT(op_call) {
            const ec_Func *callee;
            size_t nbase = fr->base + (size_t)A(1);
            if (op == OP_CALL) {
                callee = fr->mod->fref[A(0)];
            } else {
                callee = (const ec_Func *)REG(0).ref;
                if (!callee) {
                    set_err(&E, EC_ERR_RUNTIME, "call through a NULL function pointer");
                    FAIL();
                }
            }
            TICK();
            GC_CHECK();
            if (S->nframes - entry_depth >= MAX_FRAMES) {
                set_err(&E, EC_ERR_RUNTIME, "stack overflow (recursion is too deep)");
                FAIL();
            }
            if (ensure_stack(S, nbase + callee->frame_size + 1) != 0) goto oom;
            fr->pc = pc + 3;
            fr = push_frame(S);
            if (!fr) {
                fr = &S->frames[S->nframes - 1];
                goto oom;
            }
            fr->mod = callee->mod;
            fr->fn = callee;
            fr->pc = 0;
            fr->base = nbase;
            code = callee->code;
            R = S->stack + nbase;
            pc = 0;
            DISPATCH();
        }
        case OP_RET: HOT(op_ret) {
            int32_t n = A(1);
            if (n) memmove(&R[0], &R[A(0)], (size_t)n * sizeof *R);
            if (fr->fn == &fr->mod->funcs[fr->mod->init_index])
                ((ec_Module *)fr->mod)->init_state = EC_INIT_DONE;
            S->nframes--;
            if (S->nframes == entry_depth) {
                if (results && nresults) memcpy(results, R, nresults * sizeof *R);
                if (!nested) S->has_error = 0; /* errors that natives handled */
                return EC_OK;
            }
            fr = &S->frames[S->nframes - 1];
            code = fr->fn->code;
            R = S->stack + fr->base;
            pc = fr->pc;
            DISPATCH();
        }
        case OP_TRAP: {
            const ec_String *s = fr->mod->strings[A(0)];
            set_err(&E, EC_ERR_RUNTIME, "%.*s", (int)ec_str_len(s), ec_str_data(s));
            FAIL();
        }
        case OP_CONCAT: {
            int too_long;
            ec_String *s;
            GC_CHECK();
            s = ec_str_concat(S, (const ec_String *)REG(1).ref, (const ec_String *)REG(2).ref,
                              &too_long);
            if (!s && too_long) {
                set_err(&E, EC_ERR_RUNTIME, "string is too long");
                FAIL();
            }
            if (!s && (REG(1).ref || REG(2).ref)) goto oom;
            REG(0).ref = s;
            break;
        }
        case OP_SLEN:
            REG(0).i = ec_str_len((const ec_String *)REG(1).ref);
            break;
        case OP_SIDX: {
            const ec_String *s = (const ec_String *)REG(1).ref;
            int64_t i;
            if (check_index(REG(2), A(3), ec_str_len(s), &i, &E, "a string") != 0) FAIL();
            REG(0).u = (unsigned char)ec_str_data(s)[i];
            break;
        }
        case OP_SUBSTR: {
            const ec_String *s = (const ec_String *)REG(1).ref;
            int64_t lo = REG(2).i, hi = REG(3).i, len = ec_str_len(s);
            ec_String *r;
            GC_CHECK();
            if (lo < 0 || hi < lo || hi > len) {
                set_err(&E, EC_ERR_RUNTIME, "slice [%lld:%lld] is out of range for a string of "
                                            "length %lld",
                        (long long)lo, (long long)hi, (long long)len);
                FAIL();
            }
            if (lo == 0 && hi == len) {
                REG(0).ref = (void *)s;
                break;
            }
            r = hi > lo ? ec_str_new(S, ec_str_data(s) + lo, (size_t)(hi - lo)) : NULL;
            if (hi > lo && !r) goto oom;
            REG(0).ref = r;
            break;
        }
        case OP_SNEXT: {
            const ec_String *s = (const ec_String *)REG(1).ref;
            int64_t p = REG(2).i;
            uint32_t cp;
            TICK(); /* before any register changes: a yield re-runs this instruction */
            size_t n;
            if (p >= (int64_t)ec_str_len(s)) {
                pc = (uint32_t)A(3);
                continue;
            }
            n = ec_utf8_decode((const unsigned char *)ec_str_data(s) + p,
                               (size_t)(ec_str_len(s) - p), &cp);
            REG(0).u = cp;
            REG(2).i = p + (int64_t)n;
            break;
        }
        case OP_NEWDYN: {
            const ec_Layout *L = &fr->mod->layouts[A(1)];
            ec_Dyn *d;
            GC_CHECK();
            d = ec_dyn_new(S, L->nslots, L);
            if (!d) goto oom;
            REG(0).ref = d;
            break;
        }
        case OP_DLEN: {
            const ec_Dyn *d = (const ec_Dyn *)REG(1).ref;
            REG(0).i = d ? d->len : 0;
            break;
        }
        case OP_APUSH: {
            ec_Dyn *d = (ec_Dyn *)REG(0).ref;
            int rc;
            GC_CHECK();
            rc = ec_dyn_reserve(S, d, 1);
            if (rc == -2) {
                set_err(&E, EC_ERR_RUNTIME, "dynamic array is too long");
                FAIL();
            }
            if (rc) goto oom;
            memcpy(&d->data[(size_t)d->len * d->esz], &REG(1), d->esz * sizeof *R);
            d->len++;
            break;
        }
        case OP_APOP: {
            ec_Dyn *d = (ec_Dyn *)REG(1).ref;
            if (d->len == 0) {
                set_err(&E, EC_ERR_RUNTIME, "array_pop on an empty dynamic array");
                FAIL();
            }
            d->len--;
            memmove(&REG(0), &d->data[(size_t)d->len * d->esz], d->esz * sizeof *R);
            break;
        }
        case OP_AINS: {
            ec_Dyn *d = (ec_Dyn *)REG(0).ref;
            int64_t i;
            int rc;
            GC_CHECK();
            /* inserting at index len (the end) is allowed */
            if (check_index(REG(1), A(2), (uint64_t)d->len + 1, &i, &E, "array_insert on an array")
                != 0)
                FAIL();
            rc = ec_dyn_reserve(S, d, 1);
            if (rc == -2) {
                set_err(&E, EC_ERR_RUNTIME, "dynamic array is too long");
                FAIL();
            }
            if (rc) goto oom;
            memmove(&d->data[(size_t)(i + 1) * d->esz], &d->data[(size_t)i * d->esz],
                    (size_t)(d->len - i) * d->esz * sizeof *R);
            memcpy(&d->data[(size_t)i * d->esz], &REG(3), d->esz * sizeof *R);
            d->len++;
            break;
        }
        case OP_AREM: {
            ec_Dyn *d = (ec_Dyn *)REG(0).ref;
            int64_t i;
            if (check_index(REG(1), A(2), d->len, &i, &E, "array_remove on an array") != 0) FAIL();
            memmove(&d->data[(size_t)i * d->esz], &d->data[(size_t)(i + 1) * d->esz],
                    (size_t)(d->len - i - 1) * d->esz * sizeof *R);
            d->len--;
            break;
        }
        case OP_ACLR:
            ((ec_Dyn *)REG(0).ref)->len = 0;
            break;
        case OP_PRINT: {
            const ec_Fmt *f = &fr->mod->fmts[A(0)];
            GC_CHECK();
            S->scratch.count = 0;
            if (ec_format_print(S, f, &REG(1)) != 0) goto oom;
            if (scratch_add(S, "\n", 1) != 0) goto oom;
            if (S->out) S->out(S->io_ud, S->scratch.items, S->scratch.count);
            break;
        }
        case OP_FMT: {
            const ec_Fmt *f = &fr->mod->fmts[A(1)];
            ec_String *s;
            GC_CHECK();
            S->scratch.count = 0;
            if (ec_format_print(S, f, &REG(2)) != 0) goto oom;
            s = S->scratch.count ? ec_str_new(S, S->scratch.items, S->scratch.count) : NULL;
            if (S->scratch.count && !s) goto oom;
            REG(0).ref = s;
            break;
        }
        case OP_SBFMT: {
            const ec_Fmt *f = &fr->mod->fmts[A(1)];
            ec_Value *slot;
            ec_Buf *b;
            int rc;
            GC_CHECK();
            slot = deref(&REG(0), 1, &E);
            if (!slot) FAIL();
            S->scratch.count = 0;
            if (ec_format_print(S, f, &REG(2)) != 0) goto oom;
            b = (ec_Buf *)slot->ref;
            if (!b) {
                b = ec_buf_new(S);
                if (!b) goto oom;
            }
            rc = ec_buf_reserve(S, b, S->scratch.count);
            if (rc == -2) {
                set_err(&E, EC_ERR_RUNTIME, "StringBuilder text is too long");
                FAIL();
            }
            if (rc) goto oom;
            memcpy(b->data + b->len, S->scratch.items, S->scratch.count);
            b->len += (uint32_t)S->scratch.count;
            slot->ref = b;
            break;
        }
        case OP_TOSTR: {
            ec_String *s;
            GC_CHECK();
            S->scratch.count = 0;
            if (A(2) == K_STR) {
                REG(0) = REG(1);
                break;
            }
            if (ec_format_value(S, REG(1), A(2)) != 0) goto oom;
            s = ec_str_new(S, S->scratch.items, S->scratch.count);
            if (!s) goto oom;
            REG(0).ref = s;
            break;
        }
        case OP_SHOW: {
            ec_String *s;
            GC_CHECK();
            S->scratch.count = 0;
            if (ec_show_value(S, ec_str_data(fr->mod->strings[A(2)]), &REG(1)) != 0) goto oom;
            s = ec_str_new(S, S->scratch.items, S->scratch.count);
            if (!s) goto oom;
            REG(0).ref = s;
            break;
        }
        case OP_ASSERT:
            if (!REG(0).u) {
                if (A(2)) {
                    const ec_String *m = (const ec_String *)REG(1).ref;
                    set_err(&E, EC_ERR_RUNTIME, "assertion failed: %.*s", (int)ec_str_len(m),
                            ec_str_data(m));
                } else {
                    set_err(&E, EC_ERR_RUNTIME, "assertion failed");
                }
                FAIL();
            }
            break;
        case OP_MKPTR: {
            int32_t objr = A(1), offr = A(3);
            void *obj;
            if (objr < 0) GLOBALS_READY();
            obj = objr < 0 ? (void *)fr->mod->gobj : R[objr].ref;
            int64_t off = (int64_t)A(2) + (offr >= 0 ? R[offr].i : 0);
            if (!obj) {
                set_err(&E, EC_ERR_RUNTIME, "null pointer dereference");
                FAIL();
            }
            REG(0).ref = obj;
            R[A(0) + 1].i = off;
            break;
        }
        case OP_NEWBOX: {
            const ec_Layout *L = &fr->mod->layouts[A(1)];
            ec_Dyn *b;
            int too_big;
            GC_CHECK();
            b = ec_dyn_new_len(S, L->nslots, L, 1, &too_big);
            if (!b) goto oom;
            if (L->needs_init && zinit(S, fr->mod, L, b->data) != 0) goto oom;
            REG(0).ref = b;
            break;
        }
        case OP_NEWARR: {
            const ec_Layout *L = &fr->mod->layouts[A(1)];
            ec_Value nv = REG(2);
            ec_Dyn *b;
            int too_big;
            uint32_t i;
            GC_CHECK();
            if (A(3) && nv.i < 0) {
                set_err(&E, EC_ERR_RUNTIME, "new: element count %lld is negative",
                        (long long)nv.i);
                FAIL();
            }
            b = ec_dyn_new_len(S, L->nslots, L, nv.u, &too_big);
            if (!b && too_big) {
                set_err(&E, EC_ERR_RUNTIME, "new: %llu elements is too many",
                        (unsigned long long)nv.u);
                FAIL();
            }
            if (!b) goto oom;
            if (L->needs_init) {
                for (i = 0; i < b->len; i++)
                    if (zinit(S, fr->mod, L, b->data + (size_t)i * b->esz) != 0) goto oom;
            }
            REG(0).ref = b;
            R[A(0) + 1].i = 0;
            R[A(0) + 2].i = (int64_t)b->len;
            break;
        }
        case OP_SUBSL: {
            ec_Value *sv = &REG(0);
            int64_t len = sv[2].i;
            int64_t lo = A(1) >= 0 ? R[A(1)].i : 0;
            int64_t hi = A(2) >= 0 ? R[A(2)].i : len;
            if (lo < 0 || hi < lo || hi > len) {
                set_err(&E, EC_ERR_RUNTIME, "slice [%lld:%lld] is out of range for length %lld",
                        (long long)lo, (long long)hi, (long long)len);
                FAIL();
            }
            sv[1].i += lo * A(3);
            sv[2].i = hi - lo;
            break;
        }
        case OP_DSLICE: {
            ec_Dyn *d = (ec_Dyn *)REG(1).ref;
            REG(0).ref = d;
            R[A(0) + 1].i = 0;
            R[A(0) + 2].i = d ? (int64_t)d->len : 0;
            break;
        }
        case OP_LOADF:
            REG(0).ref = (void *)fr->mod->fref[A(1)];
            break;
        case OP_COPY: {
            const ec_Value *dv = &REG(0), *sv = &REG(1);
            int64_t n = sv[2].i, esz = A(2);
            ec_Dyn *dd = (ec_Dyn *)dv[0].ref, *sd = (ec_Dyn *)sv[0].ref;
            if (n > dv[2].i) {
                set_err(&E, EC_ERR_RUNTIME, "copy: the destination has %lld elements but the "
                                            "source has %lld",
                        (long long)dv[2].i, (long long)n);
                FAIL();
            }
            if (n == 0) break;
            if ((uint64_t)(dv[1].i + n * esz) > (uint64_t)dd->len * dd->esz ||
                (uint64_t)(sv[1].i + n * esz) > (uint64_t)sd->len * sd->esz) {
                set_err(&E, EC_ERR_RUNTIME, "copy: element no longer exists (the dynamic array "
                                            "changed size)");
                FAIL();
            }
            memmove(&dd->data[dv[1].i], &sd->data[sv[1].i], (size_t)(n * esz) * sizeof *R);
            break;
        }
        case OP_NATIVE: {
            char msg[sizeof E.msg];
            ec_Value dummy;
            int rc;
            GC_CHECK();
            msg[0] = '\0';
            rc = ec_natives[A(0)].fn(S, &REG(1), A(2) >= 0 ? &REG(2) : &dummy, msg, sizeof msg);
            if (rc == EC_NATIVE_OOM) goto oom;
            if (rc != 0) {
                set_err(&E, EC_ERR_RUNTIME, "%s", msg);
                FAIL();
            }
            break;
        }
        case OP_HCALL: {
            const ec_HostFunc *hf = &S->hostfns.items[A(0)];
            size_t np = hf->nparams, i, hbase0 = S->hbase, base;
            size_t saved_pushes = S->native_pushes;
            int saved_thrown = S->native_thrown, saved_code = S->native_code;
            uint32_t off = (uint32_t)A(1);
            ec_Status st;
            char why[160], tn[160];
            int err = 0, bad = 0;
            /* Natives allocate (strings they push, struct copies), so this is
             * an allocation point; a collection can also run inside a
             * native, in a script function it calls. */
            GC_CHECK();
            EC_VEC_RESERVE(&S->alloc, &S->hstack, S->hstack.count + np + 1, &err);
            if (err) goto oom;
            base = S->hstack.count;
            for (i = 0; i < np; i++) {
                const ec_XType *xt = &hf->params[i];
                if (xt->k == 'H' && R[off].ref && ((const ec_Handle *)R[off].ref)->closed) {
                    S->hstack.count = base;
                    set_err(&E, EC_ERR_RUNTIME,
                            "'%s' was used after it was closed (argument %u of '%s')",
                            S->hosttypes.items[xt->tid].name, (unsigned)(i + 1), hf->name);
                    FAIL();
                }
                if (ec_slots_to_host(S, xt, &R[off], &S->hstack.items[base + i]) != 0) {
                    S->hstack.count = base;
                    goto oom;
                }
                S->hstack.count = base + i + 1;
                off += ec_xtype_slots(S, xt);
            }
            fr->pc = pc;
            S->hbase = base;
            S->in_native++;
            S->native_thrown = 0;
            S->native_pushes = 0;
            st = hf->fn(S, hf->ud);
            S->in_native--;
            /* A script function the native called may have moved the stacks. */
            fr = &S->frames[S->nframes - 1];
            R = S->stack + fr->base;
            if (st == EC_OK && hf->ret.k != 'v') {
                if (S->native_pushes == 0 || S->hstack.count <= base) {
                    set_err(&E, EC_ERR_RUNTIME, "native function '%s' did not push a result",
                            hf->name);
                    bad = 1;
                } else {
                    int rc = ec_host_to_slots(S, &S->hstack.items[S->hstack.count - 1], &hf->ret,
                                              &REG(2), why, sizeof why);
                    ec_xtype_name(S, &hf->ret, tn, sizeof tn);
                    if (rc == -2)
                        set_err(&E, EC_ERR_RUNTIME, "native function '%s' returned %s, which "
                                                    "does not fit in its result type '%s'",
                                hf->name, why, tn);
                    else if (rc != 0)
                        set_err(&E, EC_ERR_RUNTIME, "native function '%s' returned %s, but it "
                                                    "is declared to return '%s'",
                                hf->name, why, tn);
                    bad = rc != 0;
                }
            }
            S->hstack.count = base;
            S->hbase = hbase0;
            S->native_pushes = saved_pushes;
            if (st == EC_OK) {
                S->native_thrown = saved_thrown;
                S->native_code = saved_code;
                S->nested_err = 0;
                if (bad) FAIL();
                break;
            }
            if (st == EC_ERR_MEMORY) {
                set_err(&E, EC_ERR_MEMORY, "out of memory (memory limit exceeded)");
            } else if (st == EC_ERR_LIMIT && S->nested_status == EC_ERR_LIMIT) {
                /* a script function the native called ran out of budget */
                set_err(&E, EC_ERR_LIMIT, "%s",
                        S->has_error && S->last_error.status == EC_ERR_LIMIT
                            ? S->last_error.message
                            : "instruction limit exceeded");
            } else if (st == EC_ERR_RUNTIME && S->native_thrown) {
                set_err(&E, EC_ERR_RUNTIME, "%s", S->native_msg);
                errcode = S->native_code;
            } else if (st == EC_ERR_RUNTIME && S->nested_err) {
                /* An error of a script function the native called: it
                 * continues here, with its own message, code and trace. */
                errv[0] = S->nested_errv[0];
                errv[1] = S->nested_errv[1];
                errv[2] = S->nested_errv[2];
                S->nested_err = 0;
                S->native_thrown = saved_thrown;
                S->native_code = saved_code;
                goto unwind;
            } else {
                set_err(&E, EC_ERR_RUNTIME, "native function '%s' failed (%s)", hf->name,
                        ec_status_name(st));
            }
            S->native_thrown = saved_thrown;
            S->native_code = saved_code;
            S->nested_err = 0;
            FAIL();
        }
        case OP_THROW: {
            const ec_Value *ev = &REG(0);
            GC_CHECK();
            errv[0] = ev[0];
            errv[1] = ev[1];
            errv[2] = ev[2];
            frame_pos(fr, pc, &oline, &ocol);
            ofile = fr->mod->file;
            if (!ec_str_len((const ec_String *)errv[2].ref)) {
                ec_String *t;
                S->scratch.count = 0;
                if (build_trace(S, pc) != 0) goto oom;
                t = ec_str_new(S, S->scratch.items, S->scratch.count);
                if (!t) goto oom;
                errv[2].ref = t;
            }
            goto unwind;
        }
        default:
            set_err(&E, EC_ERR_RUNTIME, "internal error: bad opcode %d", (int)op);
            FAIL();
        }
        pc += 1u + ec_op_nargs[op];
#if EC_THREADED
        DISPATCH();
#endif
    }

limit:
    if (S->limit_mode == EC_LIMIT_YIELD && !nested) {
        /* Suspend; ec_vm_resume re-runs this instruction. */
        fr->pc = pc;
        return EC_YIELD;
    }
    set_err(&E, EC_ERR_LIMIT, "%s",
            S->limit_mode == EC_LIMIT_YIELD
                ? "instruction limit exceeded (a script called from a native function cannot "
                  "yield)"
                : "instruction limit exceeded");
    goto fail;

oom:
    if (!gc_tried) {
        /* Collect everything collectable, then retry the instruction. */
        S->gc_force = 1;
        goto next_instr;
    }
    set_err(&E, EC_ERR_MEMORY, "out of memory (memory limit exceeded)");
fail:
    frame_pos(fr, pc, &oline, &ocol);
    ofile = fr->mod->file;
    if (E.status == EC_ERR_RUNTIME) {
        /* A catchable error: build its value (message, code -1, trace). */
        ec_String *msg = ec_str_new(S, E.msg, strlen(E.msg)), *tr = NULL;
        if (msg) {
            errv[0].ref = msg; /* in case building the trace collects nothing; no GC here */
            S->scratch.count = 0;
            if (build_trace(S, pc) == 0) tr = ec_str_new(S, S->scratch.items, S->scratch.count);
        }
        if (!msg || !tr) {
            set_err(&E, EC_ERR_MEMORY, "out of memory (memory limit exceeded)");
            goto uncatchable;
        }
        errv[0].ref = msg;
        errv[1].i = errcode;
        errv[2].ref = tr;
        errcode = -1;
        goto unwind;
    }
uncatchable:
    S->scratch.count = 0;
    if (build_trace(S, pc) != 0) S->scratch.count = 0;
    if (nested) {
        /* The native that started this run decides what happens next. */
        ec_set_last_error(S, E.status, ofile, oline, ocol, E.msg, strlen(E.msg), -1,
                          S->scratch.items, S->scratch.count);
        S->nested_status = E.status;
    } else {
        report(S, E.status, -1, ofile, oline, ocol, E.msg, strlen(E.msg), S->scratch.items,
               S->scratch.count);
        if (E.status == EC_ERR_LIMIT) S->interrupted = 0;
    }
    S->nframes = entry_depth;
    return E.status;

unwind : {
    uint32_t spc = pc;
    int raising = 1;
    for (;;) {
        /* A caller whose pc is 0 has not started (initializers run above it). */
        const ec_Handler *h = raising || fr->pc ? find_handler(fr->fn, spc) : NULL;
        raising = 0;
        if (h) {
            R = S->stack + fr->base;
            R[h->slot] = errv[0];
            R[h->slot + 1] = errv[1];
            R[h->slot + 2] = errv[2];
            code = fr->fn->code;
            pc = h->target;
            goto next_instr;
        }
        if (S->nframes - 1 == entry_depth) break;
        S->nframes--;
        fr = &S->frames[S->nframes - 1];
        spc = fr->pc ? fr->pc - 1 : 0;
    }
    {
        const ec_String *m = (const ec_String *)errv[0].ref;
        const ec_String *t = (const ec_String *)errv[2].ref;
        char tfile[260];
        if (trace_origin(ec_str_data(t), ec_str_len(t), tfile, sizeof tfile, &oline, &ocol))
            ofile = tfile;
        if (nested) {
            /* Returned to the native; rethrown if the native returns it. */
            ec_set_last_error(S, EC_ERR_RUNTIME, ofile, oline, ocol, ec_str_data(m),
                              ec_str_len(m), (int)errv[1].i, ec_str_data(t), ec_str_len(t));
            S->nested_err = 1;
            S->nested_errv[0] = errv[0];
            S->nested_errv[1] = errv[1];
            S->nested_errv[2] = errv[2];
        } else {
            report(S, EC_ERR_RUNTIME, (int)errv[1].i, ofile, oline, ocol, ec_str_data(m),
                   ec_str_len(m), ec_str_data(t), ec_str_len(t));
        }
    }
    S->nframes = entry_depth;
    return EC_ERR_RUNTIME;
}

#if EC_THREADED
#  pragma GCC diagnostic pop
#endif
#undef A
#undef REG
#undef FAIL
#undef TICK
#undef GC_CHECK
#undef GLOBALS_READY
}
