/*
 * stdlib.c - library functions implemented in C (see stdlib.h).
 */
#include "vm/stdlib.h"

#include "api/state.h"
#include "core/ckd.h"
#include "front/lexer.h"
#include "vm/object.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ec_LayoutSlot string_slot = {LK_STR, 0};
/* Layout of a one-string element, for string arrays built in C. */
const ec_Layout ec_layout_string = {1, 1, 0, &string_slot, NULL};

#define ARGS ec_State *S, const ec_Value *a, ec_Value *ret, char *err, size_t errn
#define UNUSED_ARGS (void)S, (void)a, (void)ret, (void)err, (void)errn

static const ec_String *str(const ec_Value *v) {
    return (const ec_String *)v->ref;
}

/* The slot a pointer argument {obj, off} designates, or NULL after writing
 * an error. */
static ec_Value *ptr_slot(const ec_Value *p, const char *fname, char *err, size_t errn) {
    ec_Dyn *d = (ec_Dyn *)p[0].ref;
    if (!d) {
        snprintf(err, errn, "%s: null pointer dereference", fname);
        return NULL;
    }
    if ((uint64_t)p[1].i >= (uint64_t)d->len * d->esz) {
        if (d->obj.chunk == EC_CHUNK_DEAD) snprintf(err, errn, "%s: %s", fname, EC_ARENA_GONE);
        else snprintf(err, errn, "%s: pointer refers to an element that no longer exists", fname);
        return NULL;
    }
    return &d->data[p[1].i];
}

/* ---- math ------------------------------------------------------------------------------ */

#define MATH1(name, expr)                       \
    static int f_##name(ARGS) {                 \
        double x = a[0].f64;                    \
        UNUSED_ARGS;                            \
        ret->f64 = (expr);                      \
        return 0;                               \
    }
#define MATH2(name, expr)                       \
    static int f_##name(ARGS) {                 \
        double x = a[0].f64, y = a[1].f64;      \
        UNUSED_ARGS;                            \
        ret->f64 = (expr);                      \
        return 0;                               \
    }

MATH1(sqrt, sqrt(x))
MATH1(sin, sin(x))
MATH1(cos, cos(x))
MATH1(tan, tan(x))
MATH1(asin, asin(x))
MATH1(acos, acos(x))
MATH1(atan, atan(x))
MATH1(exp, exp(x))
MATH1(log, log(x))
MATH1(log10, log10(x))
MATH1(log2, log2(x))
MATH1(floor, floor(x))
MATH1(ceil, ceil(x))
MATH1(round, round(x))
MATH1(trunc, trunc(x))
MATH2(pow, pow(x, y))
MATH2(atan2, atan2(x, y))
MATH2(fmod, fmod(x, y))
MATH2(hypot, hypot(x, y))

static int f_is_nan(ARGS) {
    UNUSED_ARGS;
    ret->u = isnan(a[0].f64) ? 1 : 0;
    return 0;
}

static int f_is_inf(ARGS) {
    UNUSED_ARGS;
    ret->u = isinf(a[0].f64) ? 1 : 0;
    return 0;
}

/* ---- strings ------------------------------------------------------------------------------ */

/* Byte offset of the first `needle` in `hay` at or after `from`, or -1. */
static int64_t find(const ec_String *hay, const ec_String *needle, uint32_t from) {
    uint32_t hl = ec_str_len(hay), nl = ec_str_len(needle), i;
    const char *h = ec_str_data(hay), *n = ec_str_data(needle);
    if (nl == 0) return from <= hl ? (int64_t)from : -1;
    if (nl > hl) return -1;
    for (i = from; i + nl <= hl; i++)
        if (h[i] == n[0] && memcmp(h + i, n, nl) == 0) return i;
    return -1;
}

static int f_string_find(ARGS) {
    UNUSED_ARGS;
    ret->i = find(str(&a[0]), str(&a[1]), 0);
    return 0;
}

static int f_string_contains(ARGS) {
    UNUSED_ARGS;
    ret->u = find(str(&a[0]), str(&a[1]), 0) >= 0;
    return 0;
}

static int f_string_starts_with(ARGS) {
    const ec_String *s = str(&a[0]), *p = str(&a[1]);
    UNUSED_ARGS;
    ret->u = ec_str_len(p) <= ec_str_len(s) &&
             memcmp(ec_str_data(s), ec_str_data(p), ec_str_len(p)) == 0;
    return 0;
}

static int f_string_ends_with(ARGS) {
    const ec_String *s = str(&a[0]), *p = str(&a[1]);
    uint32_t sl = ec_str_len(s), pl = ec_str_len(p);
    UNUSED_ARGS;
    ret->u = pl <= sl && memcmp(ec_str_data(s) + sl - pl, ec_str_data(p), pl) == 0;
    return 0;
}

static int f_string_compare(ARGS) {
    UNUSED_ARGS;
    ret->i = ec_str_cmp(str(&a[0]), str(&a[1]));
    return 0;
}

/* Return a new string (or the empty string) for bytes [p, p+n). */
static int make_str(ec_State *S, ec_Value *ret, const char *p, size_t n) {
    ec_String *r;
    if (n == 0) {
        ret->ref = NULL;
        return 0;
    }
    r = ec_str_new(S, p, n);
    if (!r) return EC_NATIVE_OOM;
    ret->ref = r;
    return 0;
}

static int is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static int f_string_trim(ARGS) {
    const ec_String *s = str(&a[0]);
    const char *p = ec_str_data(s);
    size_t lo = 0, hi = ec_str_len(s);
    UNUSED_ARGS;
    while (lo < hi && is_space(p[lo])) lo++;
    while (hi > lo && is_space(p[hi - 1])) hi--;
    if (lo == 0 && hi == ec_str_len(s)) {
        ret->ref = (void *)s;
        return 0;
    }
    return make_str(S, ret, p + lo, hi - lo);
}

static int map_case(ec_State *S, const ec_Value *a, ec_Value *ret, int upper) {
    const ec_String *s = str(&a[0]);
    uint32_t n = ec_str_len(s), i;
    ec_String *r;
    if (n == 0) {
        ret->ref = NULL;
        return 0;
    }
    r = ec_str_new(S, ec_str_data(s), n);
    if (!r) return EC_NATIVE_OOM;
    for (i = 0; i < n; i++) {
        char c = EC_STR_DATA(r)[i];
        if (upper && c >= 'a' && c <= 'z') EC_STR_DATA(r)[i] = (char)(c - 32);
        if (!upper && c >= 'A' && c <= 'Z') EC_STR_DATA(r)[i] = (char)(c + 32);
    }
    ret->ref = r;
    return 0;
}

static int f_string_to_upper(ARGS) {
    UNUSED_ARGS;
    return map_case(S, a, ret, 1);
}

static int f_string_to_lower(ARGS) {
    UNUSED_ARGS;
    return map_case(S, a, ret, 0);
}

/* Build text in S->scratch, then make a string of it. */
static int scratch_put(ec_State *S, const char *p, size_t n) {
    int e = 0;
    if (S->scratch.count + n > EC_MAX_STRING_LEN) return 1;
    EC_VEC_RESERVE(&S->alloc, &S->scratch, S->scratch.count + n, &e);
    if (e) return EC_NATIVE_OOM;
    if (n) memcpy(S->scratch.items + S->scratch.count, p, n);
    S->scratch.count += n;
    return 0;
}

static int finish_scratch(ec_State *S, ec_Value *ret, int rc, const char *fname, char *err,
                          size_t errn) {
    if (rc == 1) {
        snprintf(err, errn, "%s: the result is too long", fname);
        return EC_NATIVE_ERROR;
    }
    if (rc) return rc;
    return make_str(S, ret, S->scratch.items, S->scratch.count);
}

static int f_string_replace(ARGS) {
    const ec_String *s = str(&a[0]), *from = str(&a[1]), *to = str(&a[2]);
    uint32_t pos = 0;
    int64_t at;
    int rc = 0;
    UNUSED_ARGS;
    if (ec_str_len(from) == 0) {
        snprintf(err, errn, "string_replace: the text to replace is empty");
        return EC_NATIVE_ERROR;
    }
    S->scratch.count = 0;
    while (rc == 0 && (at = find(s, from, pos)) >= 0) {
        rc = scratch_put(S, ec_str_data(s) + pos, (size_t)(at - pos));
        if (rc == 0) rc = scratch_put(S, ec_str_data(to), ec_str_len(to));
        pos = (uint32_t)at + ec_str_len(from);
    }
    if (rc == 0) rc = scratch_put(S, ec_str_data(s) + pos, ec_str_len(s) - pos);
    return finish_scratch(S, ret, rc, "string_replace", err, errn);
}

static int f_string_repeat(ARGS) {
    const ec_String *s = str(&a[0]);
    int64_t n = a[1].i, i;
    int rc = 0;
    UNUSED_ARGS;
    if (n < 0) {
        snprintf(err, errn, "string_repeat: count %lld is negative", (long long)n);
        return EC_NATIVE_ERROR;
    }
    if (ec_str_len(s) && (uint64_t)n * ec_str_len(s) > EC_MAX_STRING_LEN) {
        snprintf(err, errn, "string_repeat: the result is too long");
        return EC_NATIVE_ERROR;
    }
    S->scratch.count = 0;
    for (i = 0; i < n && rc == 0; i++) rc = scratch_put(S, ec_str_data(s), ec_str_len(s));
    return finish_scratch(S, ret, rc, "string_repeat", err, errn);
}

static int f_string_join(ARGS) {
    /* a[0..2]: const string parts[]; a[3]: separator */
    const ec_Dyn *d = (const ec_Dyn *)a[0].ref;
    int64_t off = a[1].i, n = a[2].i, i;
    const ec_String *sep = str(&a[3]);
    int rc = 0;
    UNUSED_ARGS;
    if (n && (uint64_t)(off + n) > (uint64_t)d->len * d->esz) {
        if (d->obj.chunk == EC_CHUNK_DEAD)
            snprintf(err, errn, "string_join: %s", EC_ARENA_GONE);
        else
            snprintf(err, errn, "string_join: element no longer exists (the array changed size)");
        return EC_NATIVE_ERROR;
    }
    S->scratch.count = 0;
    for (i = 0; i < n && rc == 0; i++) {
        const ec_String *p = (const ec_String *)d->data[off + i].ref;
        if (i) rc = scratch_put(S, ec_str_data(sep), ec_str_len(sep));
        if (rc == 0) rc = scratch_put(S, ec_str_data(p), ec_str_len(p));
    }
    return finish_scratch(S, ret, rc, "string_join", err, errn);
}

static int f_string_split(ARGS) {
    const ec_String *s = str(&a[0]), *sep = str(&a[1]);
    ec_Dyn *out;
    uint32_t pos = 0;
    int64_t at;
    UNUSED_ARGS;
    if (ec_str_len(sep) == 0) {
        snprintf(err, errn, "string_split: the separator is empty");
        return EC_NATIVE_ERROR;
    }
    out = ec_dyn_new(S, 1, &ec_layout_string);
    if (!out) return EC_NATIVE_OOM;
    for (;;) {
        ec_String *part = NULL;
        uint32_t end;
        at = find(s, sep, pos);
        end = at >= 0 ? (uint32_t)at : ec_str_len(s);
        if (end > pos) {
            part = ec_str_new(S, ec_str_data(s) + pos, end - pos);
            if (!part) return EC_NATIVE_OOM;
        }
        if (ec_dyn_reserve(S, out, 1) != 0) return EC_NATIVE_OOM;
        out->data[out->len++].ref = part;
        if (at < 0) break;
        pos = (uint32_t)at + ec_str_len(sep);
    }
    ret->ref = out;
    return 0;
}

/* ---- parsing -------------------------------------------------------------------------- */

static int f_parse_int(ARGS) {
    const ec_String *s = str(&a[0]);
    const char *p = ec_str_data(s), *end = p + ec_str_len(s);
    int neg = 0;
    int64_t v = 0;
    ec_Value *out = ptr_slot(&a[1], "parse_int", err, errn);
    UNUSED_ARGS;
    if (!out) return EC_NATIVE_ERROR;
    ret->u = 0;
    if (p < end && (*p == '-' || *p == '+')) neg = *p++ == '-';
    if (p == end) return 0;
    for (; p < end; p++) {
        if (*p < '0' || *p > '9') return 0;
        v = v * 10 + (*p - '0');
        if (v > (int64_t)INT32_MAX + 1) return 0;
    }
    if (neg) v = -v;
    if (v < INT32_MIN || v > INT32_MAX) return 0;
    out->i = v;
    ret->u = 1;
    return 0;
}

static int f_parse_double(ARGS) {
    const ec_String *s = str(&a[0]);
    const char *p = ec_str_data(s);
    size_t n = ec_str_len(s), i = 0;
    char buf[128], *endp;
    int digits = 0;
    double v;
    ec_Value *out = ptr_slot(&a[1], "parse_double", err, errn);
    UNUSED_ARGS;
    if (!out) return EC_NATIVE_ERROR;
    ret->u = 0;
    /* Validate the syntax ourselves: [sign] digits [. digits] [e [sign] digits] */
    if (n == 0 || n >= sizeof buf) return 0;
    if (p[i] == '+' || p[i] == '-') i++;
    while (i < n && p[i] >= '0' && p[i] <= '9') i++, digits++;
    if (i < n && p[i] == '.') {
        i++;
        while (i < n && p[i] >= '0' && p[i] <= '9') i++, digits++;
    }
    if (!digits) return 0;
    if (i < n && (p[i] == 'e' || p[i] == 'E')) {
        int ed = 0;
        i++;
        if (i < n && (p[i] == '+' || p[i] == '-')) i++;
        while (i < n && p[i] >= '0' && p[i] <= '9') i++, ed++;
        if (!ed) return 0;
    }
    if (i != n) return 0;
    memcpy(buf, p, n);
    buf[n] = '\0';
    errno = 0;
    v = strtod(buf, &endp);
    if (*endp != '\0') return 0;
    out->f64 = v;
    ret->u = 1;
    return 0;
}

/* ---- StringBuilder --------------------------------------------------------------------------- */

static int sb_add(ec_State *S, const ec_Value *p, const char *data, size_t n, char *err,
                  size_t errn, const char *fname) {
    ec_Value *slot = ptr_slot(p, fname, err, errn);
    ec_Buf *b;
    int rc;
    if (!slot) return EC_NATIVE_ERROR;
    b = (ec_Buf *)slot->ref;
    if (!b) {
        b = ec_buf_new(S);
        if (!b) return EC_NATIVE_OOM;
    }
    rc = ec_buf_reserve(S, b, n);
    if (rc == -2) {
        snprintf(err, errn, "%s: the %s is too long", fname,
                 fname[0] == 'b' ? "BytesBuilder's content" : "StringBuilder's text");
        return EC_NATIVE_ERROR;
    }
    if (rc) return EC_NATIVE_OOM;
    if (n) memcpy(b->data + b->len, data, n);
    b->len += (uint32_t)n;
    slot->ref = b;
    return 0;
}

static int f_sb_append(ARGS) {
    UNUSED_ARGS;
    return sb_add(S, &a[0], ec_str_data(str(&a[2])), ec_str_len(str(&a[2])), err, errn,
                  "sb_append");
}

static int f_sb_append_char(ARGS) {
    char buf[4];
    size_t n = ec_utf8_encode((uint32_t)a[2].u, buf);
    UNUSED_ARGS;
    return sb_add(S, &a[0], buf, n, err, errn, "sb_append_char");
}

static int f_sb_len(ARGS) {
    ec_Value *slot = ptr_slot(&a[0], "sb_len", err, errn);
    UNUSED_ARGS;
    if (!slot) return EC_NATIVE_ERROR;
    ret->i = slot->ref ? ((ec_Buf *)slot->ref)->len : 0;
    return 0;
}

static int f_sb_to_string(ARGS) {
    ec_Value *slot = ptr_slot(&a[0], "sb_to_string", err, errn);
    const ec_Buf *b;
    UNUSED_ARGS;
    if (!slot) return EC_NATIVE_ERROR;
    b = (const ec_Buf *)slot->ref;
    return make_str(S, ret, b ? b->data : "", b ? b->len : 0);
}

static int f_sb_clear(ARGS) {
    ec_Value *slot = ptr_slot(&a[0], "sb_clear", err, errn);
    UNUSED_ARGS;
    if (!slot) return EC_NATIVE_ERROR;
    if (slot->ref) ((ec_Buf *)slot->ref)->len = 0;
    return 0;
}

/* ---- table ------------------------------------------------------------------------------------ */

/* ---- Bytes (docs/SERIALIZATION.md) ----------------------------------------------------- */

/* A Bytes value is represented exactly as a string, so the StringBuilder
 * buffer code serves BytesBuilder, and conversions share the buffer. */

static int f_bb_append(ARGS) {
    UNUSED_ARGS;
    return sb_add(S, &a[0], ec_str_data(str(&a[2])), ec_str_len(str(&a[2])), err, errn,
                  "bb_append");
}
static int f_bb_append_byte(ARGS) {
    char c = (char)(unsigned char)a[2].u;
    UNUSED_ARGS;
    return sb_add(S, &a[0], &c, 1, err, errn, "bb_append_byte");
}
static int f_bb_len(ARGS) {
    ec_Value *slot = ptr_slot(&a[0], "bb_len", err, errn);
    UNUSED_ARGS;
    if (!slot) return EC_NATIVE_ERROR;
    ret->i = slot->ref ? ((ec_Buf *)slot->ref)->len : 0;
    return 0;
}
static int f_bb_to_bytes(ARGS) {
    ec_Value *slot = ptr_slot(&a[0], "bb_to_bytes", err, errn);
    const ec_Buf *b;
    UNUSED_ARGS;
    if (!slot) return EC_NATIVE_ERROR;
    b = (const ec_Buf *)slot->ref;
    return make_str(S, ret, b ? b->data : "", b ? b->len : 0);
}
static int f_bb_clear(ARGS) {
    ec_Value *slot = ptr_slot(&a[0], "bb_clear", err, errn);
    UNUSED_ARGS;
    if (!slot) return EC_NATIVE_ERROR;
    if (slot->ref) ((ec_Buf *)slot->ref)->len = 0;
    return 0;
}

static int f_string_to_bytes(ARGS) {
    UNUSED_ARGS;
    ret->ref = a[0].ref;
    return 0;
}

/* Is p[0..n) well-formed UTF-8 (no overlong forms, surrogates or code points
 * above U+10FFFF)? */
static int valid_utf8(const unsigned char *p, size_t n) {
    size_t i = 0;
    while (i < n) {
        unsigned c = p[i];
        size_t need, k;
        uint32_t cp, min;
        if (c < 0x80) {
            i++;
            continue;
        }
        if ((c & 0xE0) == 0xC0) need = 1, cp = c & 0x1F, min = 0x80;
        else if ((c & 0xF0) == 0xE0) need = 2, cp = c & 0x0F, min = 0x800;
        else if ((c & 0xF8) == 0xF0) need = 3, cp = c & 0x07, min = 0x10000;
        else return 0;
        if (n - i - 1 < need) return 0;
        for (k = 1; k <= need; k++) {
            if ((p[i + k] & 0xC0) != 0x80) return 0;
            cp = (cp << 6) | (p[i + k] & 0x3F);
        }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
        i += need + 1;
    }
    return 1;
}

static int f_bytes_to_string(ARGS) {
    const ec_String *b = str(&a[0]);
    ec_Value *out = ptr_slot(&a[1], "bytes_to_string", err, errn);
    UNUSED_ARGS;
    if (!out) return EC_NATIVE_ERROR;
    ret->u = 0;
    if (!valid_utf8((const unsigned char *)ec_str_data(b), ec_str_len(b))) return 0;
    out->ref = a[0].ref;
    ret->u = 1;
    return 0;
}

static int f_bytes_to_hex(ARGS) {
    static const char digits[] = "0123456789abcdef";
    const ec_String *b = str(&a[0]);
    const unsigned char *p = (const unsigned char *)ec_str_data(b);
    size_t n = ec_str_len(b), i;
    UNUSED_ARGS;
    if (n == 0) {
        ret->ref = NULL;
        return 0;
    }
    if (n > EC_MAX_STRING_LEN / 2) {
        snprintf(err, errn, "bytes_to_hex: %zu bytes is too many", n);
        return EC_NATIVE_ERROR;
    }
    S->scratch.count = 0;
    for (i = 0; i < n; i++) {
        char h[2];
        h[0] = digits[p[i] >> 4];
        h[1] = digits[p[i] & 15];
        if (scratch_put(S, h, 2) != 0) return EC_NATIVE_OOM;
    }
    return make_str(S, ret, S->scratch.items, S->scratch.count);
}

/* ---- Arenas (docs/ARENAS.md) ------------------------------------------------------------- */

/* The arena a pointer argument {obj, 0} designates, or NULL after writing an
 * error. */
static ec_ArenaObj *arena_arg(const ec_Value *p, const char *fname, char *err, size_t errn) {
    ec_ArenaObj *a = (ec_ArenaObj *)p[0].ref;
    if (!a) {
        snprintf(err, errn, "%s: the arena is NULL", fname);
        return NULL;
    }
    if (a->destroyed) {
        snprintf(err, errn, "%s: the arena was destroyed", fname);
        return NULL;
    }
    return a;
}

static int f_arena_create(ARGS) {
    ec_ArenaObj *ar;
    int64_t bytes = a[0].i;
    UNUSED_ARGS;
    if (bytes < 0) {
        snprintf(err, errn, "arena_create: chunk size %lld is negative", (long long)bytes);
        return EC_NATIVE_ERROR;
    }
    ar = ec_arena_obj_new(S, bytes ? (size_t)bytes : EC_ARENA_DEFAULT_BYTES);
    if (!ar) return EC_NATIVE_OOM;
    ret[0].ref = ar;
    ret[1].i = 0;
    return 0;
}

static int f_arena_reset(ARGS) {
    ec_ArenaObj *ar = arena_arg(a, "arena_reset", err, errn);
    UNUSED_ARGS;
    if (!ar) return EC_NATIVE_ERROR;
    ec_arena_obj_reset(S, ar);
    return 0;
}

static int f_arena_destroy(ARGS) {
    ec_ArenaObj *ar = arena_arg(a, "arena_destroy", err, errn);
    UNUSED_ARGS;
    if (!ar) return EC_NATIVE_ERROR;
    ec_arena_obj_destroy(S, ar);
    return 0;
}

const ec_NativeDesc ec_natives[] = {
    {"sqrt", "d(d)", f_sqrt},
    {"sin", "d(d)", f_sin},
    {"cos", "d(d)", f_cos},
    {"tan", "d(d)", f_tan},
    {"asin", "d(d)", f_asin},
    {"acos", "d(d)", f_acos},
    {"atan", "d(d)", f_atan},
    {"exp", "d(d)", f_exp},
    {"log", "d(d)", f_log},
    {"log10", "d(d)", f_log10},
    {"log2", "d(d)", f_log2},
    {"floor", "d(d)", f_floor},
    {"ceil", "d(d)", f_ceil},
    {"round", "d(d)", f_round},
    {"trunc", "d(d)", f_trunc},
    {"pow", "d(dd)", f_pow},
    {"atan2", "d(dd)", f_atan2},
    {"fmod", "d(dd)", f_fmod},
    {"hypot", "d(dd)", f_hypot},
    {"is_nan", "b(d)", f_is_nan},
    {"is_inf", "b(d)", f_is_inf},
    {"string_find", "i(ss)", f_string_find},
    {"string_contains", "b(ss)", f_string_contains},
    {"string_starts_with", "b(ss)", f_string_starts_with},
    {"string_ends_with", "b(ss)", f_string_ends_with},
    {"string_compare", "i(ss)", f_string_compare},
    {"string_trim", "s(s)", f_string_trim},
    {"string_to_upper", "s(s)", f_string_to_upper},
    {"string_to_lower", "s(s)", f_string_to_lower},
    {"string_replace", "s(sss)", f_string_replace},
    {"string_repeat", "s(si)", f_string_repeat},
    {"string_join", "s(Zs)", f_string_join},
    {"string_split", "S(ss)", f_string_split},
    {"parse_int", "b(sI)", f_parse_int},
    {"parse_double", "b(sD)", f_parse_double},
    {"sb_append", "v(Ws)", f_sb_append},
    {"sb_append_char", "v(Wc)", f_sb_append_char},
    {"sb_len", "i(w)", f_sb_len},
    {"sb_to_string", "s(w)", f_sb_to_string},
    {"sb_clear", "v(W)", f_sb_clear},
    {"bb_append", "v(XB)", f_bb_append},
    {"bb_append_byte", "v(Xy)", f_bb_append_byte},
    {"bb_len", "i(x)", f_bb_len},
    {"bb_to_bytes", "B(x)", f_bb_to_bytes},
    {"bb_clear", "v(X)", f_bb_clear},
    {"string_to_bytes", "B(s)", f_string_to_bytes},
    {"bytes_to_string", "b(BT)", f_bytes_to_string},
    {"bytes_to_hex", "s(B)", f_bytes_to_hex},
    {"arena_create", "A(i)", f_arena_create},
    {"arena_reset", "v(A)", f_arena_reset},
    {"arena_destroy", "v(A)", f_arena_destroy},
};

const unsigned ec_nnatives = sizeof ec_natives / sizeof ec_natives[0];
