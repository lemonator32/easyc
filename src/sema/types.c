#include "sema/types.h"

#include <stdio.h>
#include <string.h>

unsigned ec_ty_int_bits(const ec_Type *t) {
    switch (t->kind) {
    case TY_I8: case TY_U8: return 8;
    case TY_I16: case TY_U16: return 16;
    case TY_I32: case TY_U32: return 32;
    case TY_I64: case TY_U64: return 64;
    default: return 0;
    }
}

int ec_ty_equal(const ec_Type *a, const ec_Type *b) {
    if (a == b) return 1;
    if (!a || !b || a->kind != b->kind) return 0;
    switch (a->kind) {
    case TY_ARRAY: return a->len == b->len && ec_ty_equal(a->elem, b->elem);
    case TY_DYNARRAY: return ec_ty_equal(a->elem, b->elem);
    case TY_MAP: return ec_ty_equal(a->key, b->key) && ec_ty_equal(a->elem, b->elem);
    case TY_PTR: case TY_SLICE: return a->cnst == b->cnst && ec_ty_equal(a->elem, b->elem);
    case TY_FUNC: {
        size_t i;
        if (a->nfparams != b->nfparams || !ec_ty_equal(a->ret, b->ret)) return 0;
        for (i = 0; i < a->nfparams; i++)
            if (!ec_ty_equal(a->fparams[i], b->fparams[i])) return 0;
        return 1;
    }
    case TY_STRUCT: case TY_ENUM: return 0; /* nominal: distinct objects */
    default: return 1;
    }
}

void ec_ty_name(const ec_Type *t, char *buf, size_t n) {
    char inner[128];
    if (!t) {
        snprintf(buf, n, "?");
        return;
    }
    switch (t->kind) {
    case TY_ARRAY:
        ec_ty_name(t->elem, inner, sizeof inner);
        snprintf(buf, n, "%s[%u]", inner, (unsigned)t->len);
        return;
    case TY_DYNARRAY:
        ec_ty_name(t->elem, inner, sizeof inner);
        snprintf(buf, n, "%s[..]", inner);
        return;
    case TY_MAP: {
        char key[128];
        ec_ty_name(t->elem, inner, sizeof inner);
        ec_ty_name(t->key, key, sizeof key);
        snprintf(buf, n, "%s[%s]", inner, key);
        return;
    }
    case TY_PTR:
        ec_ty_name(t->elem, inner, sizeof inner);
        {
            size_t k = strlen(inner);
            snprintf(buf, n, "%s%s%s*", t->cnst ? "const " : "", inner,
                     k && inner[k - 1] == '*' ? "" : " ");
        }
        return;
    case TY_SLICE:
        ec_ty_name(t->elem, inner, sizeof inner);
        snprintf(buf, n, "%s%s[]", t->cnst ? "const " : "", inner);
        return;
    case TY_FUNC: {
        size_t i, len;
        ec_ty_name(t->ret, inner, sizeof inner);
        len = (size_t)snprintf(buf, n, "%s (*)(", inner);
        for (i = 0; i < t->nfparams && len < n; i++) {
            ec_ty_name(t->fparams[i], inner, sizeof inner);
            len += (size_t)snprintf(buf + len, n - len, "%s%s", i ? ", " : "", inner);
        }
        if (len < n) snprintf(buf + len, n - len, ")");
        return;
    }
    case TY_NULL: snprintf(buf, n, "NULL"); return;
    case TY_UNTYPED_INT: snprintf(buf, n, "integer constant"); return;
    case TY_UNTYPED_FLOAT: snprintf(buf, n, "floating-point constant"); return;
    case TY_ERROR: snprintf(buf, n, "<error>"); return;
    default:
        snprintf(buf, n, "%s", t->name ? t->name : "?");
        return;
    }
}

int ec_int_fits(uint64_t bits, int src_signed, const ec_Type *to) {
    unsigned b = ec_ty_int_bits(to);
    if (ec_ty_is_signed(to)) {
        int64_t lo = b == 64 ? INT64_MIN : -((int64_t)1 << (b - 1));
        int64_t hi = b == 64 ? INT64_MAX : ((int64_t)1 << (b - 1)) - 1;
        if (src_signed) {
            int64_t v = (int64_t)bits;
            return v >= lo && v <= hi;
        }
        return bits <= (uint64_t)hi;
    } else {
        uint64_t hi = b == 64 ? UINT64_MAX : ((uint64_t)1 << b) - 1;
        if (src_signed && (int64_t)bits < 0) return 0;
        return bits <= hi;
    }
}

/* C size and alignment of a plain-data type (spec 3.8). */
void ec_ty_c_layout(const ec_Type *t, uint64_t *size, uint64_t *align) {
    size_t i;
    switch (t->kind) {
    case TY_BOOL: case TY_I8: case TY_U8: *size = *align = 1; return;
    case TY_I16: case TY_U16: *size = *align = 2; return;
    case TY_I32: case TY_U32: case TY_CHAR: case TY_F32: case TY_ENUM: *size = *align = 4; return;
    case TY_I64: case TY_U64: case TY_F64: *size = *align = 8; return;
    case TY_ARRAY: {
        uint64_t es, ea;
        ec_ty_c_layout(t->elem, &es, &ea);
        *size = es * t->len;
        *align = ea;
        return;
    }
    case TY_STRUCT: {
        uint64_t off = 0, maxa = 1;
        for (i = 0; i < t->nfields; i++) {
            uint64_t fs, fa;
            ec_ty_c_layout(t->fields[i].type, &fs, &fa);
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
