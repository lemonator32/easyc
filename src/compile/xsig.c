/*
 * xsig.c - exchange signatures (see xsig.h).
 */
#include "compile/xsig.h"

#include "core/vec.h"

#include <stdio.h>
#include <string.h>

typedef EC_VEC(char) Buf;

static int put(ec_Alloc *A, Buf *b, const char *s, size_t n, int *oom) {
    int err = 0;
    EC_VEC_RESERVE(A, b, b->count + n + 1, &err);
    if (err) {
        *oom = 1;
        return -1;
    }
    memcpy(b->items + b->count, s, n);
    b->count += n;
    return 0;
}

static int host_struct(const ec_Type *t) {
    return t->kind == TY_STRUCT && t->decl && t->decl->is_host && t->decl->host_index >= 0;
}

static int put_fn(ec_Alloc *A, Buf *b, const ec_Type *ret, ec_Type *const *params, size_t n,
                  int *oom);

static int put_type(ec_Alloc *A, Buf *b, const ec_Type *t, int is_result, int *oom) {
    char tmp[24];
    char c = 0;
    switch (t->kind) {
    case TY_VOID: c = is_result ? 'v' : 0; break;
    case TY_BOOL: c = 'b'; break;
    case TY_CHAR: c = 'c'; break;
    case TY_STRING: c = 's'; break;
    case TY_BYTES: c = 'B'; break;
    case TY_I8: c = 'a'; break;
    case TY_I16: c = 'h'; break;
    case TY_I32: c = 'i'; break;
    case TY_I64: c = 'l'; break;
    case TY_U8: c = 'y'; break;
    case TY_U16: c = 't'; break;
    case TY_U32: c = 'u'; break;
    case TY_U64: c = 'U'; break;
    case TY_F32: c = 'f'; break;
    case TY_F64: c = 'd'; break;
    case TY_STRUCT:
        if (!host_struct(t) || t->opaque) return -1;
        snprintf(tmp, sizeof tmp, "T%d.", (int)t->decl->host_index);
        return put(A, b, tmp, strlen(tmp), oom);
    case TY_PTR:
        if (!host_struct(t->elem)) return -1;
        snprintf(tmp, sizeof tmp, "%c%d.", t->elem->opaque ? 'H' : t->cnst ? 'Q' : 'P',
                 (int)t->elem->decl->host_index);
        return put(A, b, tmp, strlen(tmp), oom);
    case TY_FUNC:
        if (put(A, b, "F", 1, oom) != 0) return -1;
        return put_fn(A, b, t->ret, t->fparams, t->nfparams, oom);
    default: break;
    }
    if (!c) return -1;
    return put(A, b, &c, 1, oom);
}

static int put_fn(ec_Alloc *A, Buf *b, const ec_Type *ret, ec_Type *const *params, size_t n,
                  int *oom) {
    size_t i;
    if (put_type(A, b, ret, 1, oom) != 0 || put(A, b, "(", 1, oom) != 0) return -1;
    for (i = 0; i < n; i++)
        if (put_type(A, b, params[i], 0, oom) != 0) return -1;
    return put(A, b, ")", 1, oom);
}

char *ec_xsig_build(ec_Alloc *A, const ec_Type *ret, ec_Type *const *params, size_t n,
                    int *oom) {
    Buf b = {NULL, 0, 0};
    char *s;
    *oom = 0;
    if (put_fn(A, &b, ret, params, n, oom) != 0) {
        EC_VEC_FREE(A, &b);
        return NULL;
    }
    s = ec_mem_strndup(A, b.items, b.count);
    EC_VEC_FREE(A, &b);
    if (!s) *oom = 1;
    return s;
}

int ec_xsig_next(const char **p, ec_XType *out) {
    const char *s = *p;
    memset(out, 0, sizeof *out);
    out->k = *s;
    switch (*s) {
    case 'v': case 'b': case 'c': case 's': case 'B': case 'a': case 'h': case 'i': case 'l':
    case 'y': case 't': case 'u': case 'U': case 'f': case 'd':
        *p = s + 1;
        return 0;
    case 'T': case 'P': case 'Q': case 'H': {
        uint32_t n = 0;
        s++;
        if (*s < '0' || *s > '9') return -1;
        while (*s >= '0' && *s <= '9') n = n * 10 + (uint32_t)(*s++ - '0');
        if (*s != '.') return -1;
        out->tid = n;
        *p = s + 1;
        return 0;
    }
    case 'F': {
        /* a nested signature: type '(' type* ')' */
        const char *start = ++s;
        ec_XType t;
        if (ec_xsig_next(&s, &t) != 0 || *s != '(') return -1;
        s++;
        while (*s != ')') {
            if (!*s || ec_xsig_next(&s, &t) != 0) return -1;
        }
        s++;
        out->fsig = start;
        out->fsig_len = (size_t)(s - start);
        *p = s;
        return 0;
    }
    default:
        return -1;
    }
}

int ec_xsig_split(const char *sig, size_t len, ec_XType *ret, const char **params) {
    const char *p = sig, *end = sig + len;
    ec_XType t;
    int n = 0;
    if (ec_xsig_next(&p, ret) != 0 || p >= end || *p != '(') return -1;
    *params = ++p;
    while (p < end && *p != ')') {
        if (ec_xsig_next(&p, &t) != 0) return -1;
        n++;
    }
    return p < end ? n : -1;
}
