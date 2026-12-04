/*
 * embed.c - the embedding API: the value stack, native functions, calling
 * script functions from C, loading files and error reporting.
 */
#include "api/embed.h"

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

/* ---- conversions between host values and VM slots ------------------------ */

const char *ec_letter_type_name(char letter) {
    switch (letter) {
    case 'v': return "void";
    case 'b': return "bool";
    case 'c': return "char";
    case 's': return "string";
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

static const char *host_type_name(ec_ValueType t) {
    switch (t) {
    case EC_TYPE_BOOL: return "a bool";
    case EC_TYPE_INT: return "an integer";
    case EC_TYPE_DOUBLE: return "a double";
    case EC_TYPE_STRING: return "a string";
    default: return "no value";
    }
}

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

int ec_host_to_slot(const ec_HostVal *hv, char letter, ec_Value *out, char *why, size_t whyn) {
    out->u = 0;
    switch (letter) {
    case 'b':
        if (hv->type != EC_TYPE_BOOL) break;
        out->u = hv->v.u != 0;
        return 0;
    case 's':
        if (hv->type != EC_TYPE_STRING) break;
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
    default: {
        int64_t lo, hi;
        if (hv->type != EC_TYPE_INT || !int_range(letter, &lo, &hi)) break;
        if (hv->v.i < lo || hv->v.i > hi) {
            snprintf(why, whyn, "%lld", (long long)hv->v.i);
            return -2;
        }
        out->i = hv->v.i;
        return 0;
    }
    }
    snprintf(why, whyn, "%s", host_type_name(hv->type));
    return -1;
}

void ec_slot_to_host(char letter, ec_Value v, ec_HostVal *out) {
    out->v.u = 0;
    switch (letter) {
    case 'b': out->type = EC_TYPE_BOOL; out->v.u = v.u != 0; return;
    case 's': out->type = EC_TYPE_STRING; out->v.ref = v.ref; return;
    case 'f': out->type = EC_TYPE_DOUBLE; out->v.f64 = (double)v.f32; return;
    case 'd': out->type = EC_TYPE_DOUBLE; out->v.f64 = v.f64; return;
    default: out->type = EC_TYPE_INT; out->v = v; return; /* normalized 64-bit integer */
    }
}

/* ---- the value stack -------------------------------------------------------- */

static const ec_HostVal *slot_at(const ec_State *S, int index) {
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

static ec_Status push(ec_State *S, ec_ValueType t, ec_Value v) {
    ec_HostVal hv;
    int err = 0;
    if (!S) return EC_ERR_ARG;
    EC_VEC_RESERVE(&S->alloc, &S->hstack, S->hstack.count + 1, &err);
    if (err) return EC_ERR_MEMORY;
    hv.type = t;
    hv.v = v;
    S->hstack.items[S->hstack.count++] = hv;
    S->native_pushes++;
    return EC_OK;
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
    int err = 0;
    if (!S || (!s && len)) return EC_ERR_ARG;
    if (len > EC_MAX_STRING_LEN) return EC_ERR_ARG;
    /* Make room first so the new string is never left unreachable. */
    EC_VEC_RESERVE(&S->alloc, &S->hstack, S->hstack.count + 1, &err);
    if (err) return EC_ERR_MEMORY;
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

const char *ec_to_string(const ec_State *S, int index, size_t *len) {
    const ec_HostVal *hv = slot_at(S, index);
    const ec_String *s = hv && hv->type == EC_TYPE_STRING ? (const ec_String *)hv->v.ref : NULL;
    if (len) *len = ec_str_len(s);
    return ec_str_data(s);
}

/* ---- native functions ----------------------------------------------------------- */

static char te_letter(const ec_TypeExpr *te) {
    if (te->ptr_depth || te->array != ARR_NONE || te->is_funcptr) return 0;
    switch (te->base) {
    case TK_KW_VOID: return 'v';
    case TK_KW_BOOL: return 'b';
    case TK_KW_CHAR_T: return 'c';
    case TK_KW_STRING: return 's';
    case TK_KW_INT8: return 'a';
    case TK_KW_INT16: return 'h';
    case TK_KW_INT: case TK_KW_INT32: return 'i';
    case TK_KW_LONG: case TK_KW_INT64: return 'l';
    case TK_KW_BYTE: case TK_KW_UINT8: return 'y';
    case TK_KW_UINT16: return 't';
    case TK_KW_UINT: case TK_KW_UINT32: return 'u';
    case TK_KW_ULONG: case TK_KW_UINT64: return 'U';
    case TK_KW_FLOAT: return 'f';
    case TK_KW_DOUBLE: return 'd';
    default: return 0;
    }
}

static void proto_error(ec_State *S, ec_Span sp, const char *msg) {
    ec_diag_add(&S->diags, EC_SEV_ERROR, PROTO_FILE, sp.start.line, sp.start.col, 0, 0, "%s",
                msg);
}

ec_Status ec_register_native(ec_State *S, const char *prototype, ec_NativeFn fn, void *ud) {
    ec_Arena arena;
    ec_Interns interns;
    ec_Ast ast;
    ec_Status st = EC_ERR_ARG;
    size_t plen, i, errors_before;
    char *src, *sig = NULL;
    size_t sigsize = 0;
    const ec_Decl *d;
    ec_HostFunc hf;
    char msg[300];
    int err = 0;

    if (!S || !prototype || !fn) return EC_ERR_ARG;
    plen = strlen(prototype);
    src = (char *)ec_mem_alloc(&S->alloc, plen + 4);
    if (!src) return EC_ERR_MEMORY;
    memcpy(src, prototype, plen);
    memcpy(src + plen, " {}", 4); /* parse it as a function with an empty body */

    errors_before = S->diags.error_count;
    ec_arena_init(&arena, &S->alloc);
    ec_interns_init(&interns, &arena);
    if (ec_parse(&arena, &interns, &S->diags, PROTO_FILE, src, plen + 3, &ast) != 0 ||
        arena.oom) {
        if (arena.oom) st = EC_ERR_MEMORY;
        goto done;
    }
    if (ast.ndecls != 1 || ast.decls[0]->kind != D_FUNC) {
        ec_Span none;
        memset(&none, 0, sizeof none);
        proto_error(S, ast.ndecls ? ast.decls[0]->span : none,
                    "a native prototype must declare exactly one function, e.g. "
                    "\"int add(int a, int b)\"");
        goto done;
    }
    d = ast.decls[0];
    sigsize = d->u.func.nparams + 4;
    sig = (char *)ec_mem_alloc(&S->alloc, sigsize);
    if (!sig) {
        st = EC_ERR_MEMORY;
        goto done;
    }
    sig[0] = te_letter(d->u.func.ret);
    sig[1] = '(';
    for (i = 0; i < d->u.func.nparams; i++) {
        const ec_TypeExpr *te = d->u.func.params[i].te;
        sig[2 + i] = te_letter(te);
        if (!sig[2 + i] || sig[2 + i] == 'v') {
            snprintf(msg, sizeof msg,
                     "parameter '%s' of native function '%s' must be bool, char, string or a "
                     "number",
                     d->u.func.params[i].name, d->name);
            proto_error(S, te->span, msg);
            goto done;
        }
    }
    sig[2 + i] = ')';
    sig[3 + i] = '\0';
    if (!sig[0]) {
        snprintf(msg, sizeof msg,
                 "native function '%s' must return void, bool, char, string or a number",
                 d->name);
        proto_error(S, d->u.func.ret->span, msg);
        goto done;
    }
    if (d->is_export) {
        proto_error(S, d->span, "a native prototype cannot be exported");
        goto done;
    }
    if (strcmp(d->name, "main") == 0 || ec_check_is_builtin(d->name)) {
        snprintf(msg, sizeof msg, "'%s' is a built-in name and cannot be a native function",
                 d->name);
        proto_error(S, d->name_span, msg);
        goto done;
    }
    for (i = 0; i < S->hostfns.count; i++) {
        if (strcmp(S->hostfns.items[i].name, d->name) == 0) {
            snprintf(msg, sizeof msg, "native function '%s' is already registered", d->name);
            proto_error(S, d->name_span, msg);
            goto done;
        }
    }
    hf.name = ec_mem_strdup(&S->alloc, d->name);
    hf.sig = sig;
    hf.fn = fn;
    hf.ud = ud;
    if (hf.name) EC_VEC_PUSH(&S->alloc, &S->hostfns, hf, &err);
    if (!hf.name || err) {
        ec_mem_free_str(&S->alloc, hf.name);
        st = EC_ERR_MEMORY;
        goto done;
    }
    sig = NULL; /* owned by the table */
    st = EC_OK;

done:
    if (st == EC_OK && S->diags.error_count > errors_before) st = EC_ERR_ARG;
    if (sig) ec_mem_free(&S->alloc, sig, sigsize);
    ec_interns_free(&interns);
    ec_arena_free(&arena);
    ec_mem_free(&S->alloc, src, plen + 4);
    return st;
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

static ec_Status call_error(ec_State *S, const ec_Module *m, int nargs, const char *fmt, ...)
    EC_PRINTF_LIKE(4, 5);
static ec_Status call_error(ec_State *S, const ec_Module *m, int nargs, const char *fmt, ...) {
    char msg[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    ec_diag_add(&S->diags, EC_SEV_ERROR, m->file, 0, 0, 0, 0, "%s", msg);
    ec_pop(S, nargs);
    return EC_ERR_ARG;
}

ec_Status ec_call(ec_State *S, ec_Module *m, const char *name, int nargs) {
    const ec_Func *f = NULL;
    const char *sig;
    ec_Value *vals = NULL, result;
    size_t np, i, first;
    uint32_t fi = 0;
    int hidden = 0;
    ec_Status st;

    if (!S || !m || !name || nargs < 0) return EC_ERR_ARG;
    if (S->in_native)
        return call_error(S, m, nargs, "ec_call cannot be used inside a native function");
    if ((size_t)nargs > S->hstack.count - S->hbase)
        return call_error(S, m, 0, "ec_call: %d arguments requested but the stack holds %d",
                          nargs, ec_get_top(S));
    for (i = 0; i < m->nfuncs; i++) {
        if ((int32_t)i == m->init_index || strcmp(m->funcs[i].name, name) != 0) continue;
        if (!m->funcs[i].is_export) {
            hidden = 1;
            continue;
        }
        f = &m->funcs[i];
        fi = (uint32_t)i;
    }
    if (!f) {
        if (hidden)
            return call_error(S, m, nargs,
                              "function '%s' is not exported (declare it with 'export' to "
                              "call it from C)",
                              name);
        return call_error(S, m, nargs, "module has no function named '%s'", name);
    }
    sig = f->sig;
    if (!sig)
        return call_error(S, m, nargs,
                          "function '%s' cannot be called from C: its parameters and result "
                          "must be bool, char, string or numbers",
                          name);
    np = strlen(sig) - 3;
    if (np != (size_t)nargs)
        return call_error(S, m, nargs, "'%s' expects %u argument%s but %d %s given", name,
                          (unsigned)np, np == 1 ? "" : "s", nargs, nargs == 1 ? "was" : "were");
    if (np) {
        vals = (ec_Value *)ec_mem_alloc_array(&S->alloc, np, sizeof *vals);
        if (!vals) {
            ec_pop(S, nargs);
            return EC_ERR_MEMORY;
        }
    }
    first = S->hstack.count - np;
    for (i = 0; i < np; i++) {
        char why[160];
        int rc = ec_host_to_slot(&S->hstack.items[first + i], sig[2 + i], &vals[i], why,
                                 sizeof why);
        if (rc != 0) {
            const char *tn = ec_letter_type_name(sig[2 + i]);
            ec_mem_free(&S->alloc, vals, np * sizeof *vals);
            if (rc == -2)
                return call_error(S, m, nargs, "argument %u of '%s' is %s, which does not fit "
                                               "in '%s'",
                                  (unsigned)(i + 1), name, why, tn);
            return call_error(S, m, nargs, "argument %u of '%s' must be '%s', not %s",
                              (unsigned)(i + 1), name, tn, why);
        }
    }
    /* No collection can run before the VM copies the arguments to its stack. */
    ec_pop(S, nargs);
    st = ec_ensure_init(S, m);
    if (st == EC_OK) {
        result.u = 0;
        st = ec_vm_run(S, m, fi, vals, (uint32_t)np, &result, sig[0] == 'v' ? 0 : 1);
    }
    if (vals) ec_mem_free(&S->alloc, vals, np * sizeof *vals);
    if (st == EC_OK && sig[0] != 'v') {
        ec_HostVal hv;
        ec_slot_to_host(sig[0], result, &hv);
        st = push(S, hv.type, hv.v);
    }
    return st;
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
                    "cannot load files: no read_file callback is configured (set "
                    "ec_Config.read_file)");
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
    for (i = 0; i < S->hostfns.count; i++) {
        ec_mem_free_str(&S->alloc, S->hostfns.items[i].name);
        ec_mem_free_str(&S->alloc, S->hostfns.items[i].sig);
    }
    EC_VEC_FREE(&S->alloc, &S->hostfns);
    EC_VEC_FREE(&S->alloc, &S->hstack);
}
