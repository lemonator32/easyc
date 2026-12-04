/*
 * format.c - print formatting and to_string.
 *
 * Integers and strings are formatted here directly so output is identical on
 * every platform. Floating-point conversions use snprintf (with NaN and
 * infinity handled here, since C runtimes disagree on their spelling).
 * TODO(M5): replace snprintf with Ryu for to_string (plan 4.2).
 */
#include "api/state.h"
#include "front/lexer.h"
#include "vm/vm.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *ec_kind_name(int kind) {
    switch (kind) {
    case K_I8: return "int8";
    case K_I16: return "int16";
    case K_I32: return "int";
    case K_I64: return "long";
    case K_U8: return "byte";
    case K_U16: return "uint16";
    case K_U32: return "uint";
    case K_U64: return "ulong";
    case K_F32: return "float";
    case K_F64: return "double";
    case K_BOOL: return "bool";
    case K_CHAR: return "char";
    case K_STR: return "string";
    default: return "value";
    }
}

static int put(ec_State *S, const char *s, size_t n) {
    int err = 0;
    if (n == 0) return 0;
    EC_VEC_RESERVE(&S->alloc, &S->scratch, S->scratch.count + n + 1, &err);
    if (err) return -1;
    memcpy(S->scratch.items + S->scratch.count, s, n);
    S->scratch.count += n;
    return 0;
}

static int pad(ec_State *S, char c, int32_t n) {
    char buf[64];
    memset(buf, c, sizeof buf);
    while (n > 0) {
        int32_t k = n > (int32_t)sizeof buf ? (int32_t)sizeof buf : n;
        if (put(S, buf, (size_t)k) != 0) return -1;
        n -= k;
    }
    return 0;
}

/* Emit `body` with optional prefix (sign, 0x) honoring width and flags. */
static int emit_padded(ec_State *S, const char *prefix, const char *body, size_t blen,
                       const ec_FmtPiece *p, int zero_ok) {
    size_t plen = strlen(prefix);
    int32_t total = (int32_t)(plen + blen);
    int32_t padn = p->width > total ? p->width - total : 0;
    if (p->flags & EC_FMT_MINUS) {
        if (put(S, prefix, plen) || put(S, body, blen)) return -1;
        return pad(S, ' ', padn);
    }
    if ((p->flags & EC_FMT_ZERO) && zero_ok) {
        if (put(S, prefix, plen) || pad(S, '0', padn)) return -1;
        return put(S, body, blen);
    }
    if (pad(S, ' ', padn) || put(S, prefix, plen)) return -1;
    return put(S, body, blen);
}

static int fmt_int(ec_State *S, const ec_FmtPiece *p, ec_Value v, int kind) {
    char digits[80], body[1100];
    const char *prefix = "";
    uint64_t mag;
    int neg = 0, nd = 0;
    unsigned base = 10;
    int upper = p->conv == 'X';
    int32_t prec = p->prec;
    size_t blen = 0;

    if (p->conv == 'd' || p->conv == 'i') {
        if (ec_kind_is_signed(kind) && v.i < 0) {
            neg = 1;
            mag = (uint64_t)0 - v.u;
        } else {
            mag = v.u;
        }
    } else {
        /* u, x, X, o reinterpret signed values as unsigned of the same width */
        mag = v.u;
        switch (kind) {
        case K_I8: mag &= 0xFFu; break;
        case K_I16: mag &= 0xFFFFu; break;
        case K_I32: mag &= 0xFFFFFFFFu; break;
        default: break;
        }
        if (p->conv == 'x' || p->conv == 'X') base = 16;
        else if (p->conv == 'o') base = 8;
    }
    do {
        unsigned d = (unsigned)(mag % base);
        digits[nd++] = (char)(d < 10 ? '0' + d : (upper ? 'A' : 'a') + d - 10);
        mag /= base;
    } while (mag);
    if (prec == 0 && nd == 1 && digits[0] == '0') nd = 0;
    if (prec > 1000) prec = 1000;
    while (prec > nd) {
        body[blen++] = '0';
        prec--;
    }
    while (nd > 0) body[blen++] = digits[--nd];

    if (neg) prefix = "-";
    else if ((p->conv == 'd' || p->conv == 'i') && (p->flags & EC_FMT_PLUS)) prefix = "+";
    else if ((p->conv == 'd' || p->conv == 'i') && (p->flags & EC_FMT_SPACE)) prefix = " ";
    if ((p->flags & EC_FMT_HASH) && v.u != 0) {
        if (p->conv == 'x') prefix = "0x";
        else if (p->conv == 'X') prefix = "0X";
        else if (p->conv == 'o' && (blen == 0 || body[0] != '0')) prefix = "0";
    }
    return emit_padded(S, prefix, body, blen, p, p->prec < 0);
}

static int fmt_float(ec_State *S, const ec_FmtPiece *p, double x) {
    char spec[32], body[512];
    const char *prefix = "";
    size_t n = 0;
    int len;
    int upper = p->conv == 'F' || p->conv == 'E' || p->conv == 'G';

    if (isnan(x) || isinf(x)) {
        const char *word = isnan(x) ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf");
        if (!isnan(x) && x < 0) prefix = "-";
        else if (p->flags & EC_FMT_PLUS) prefix = "+";
        else if (p->flags & EC_FMT_SPACE) prefix = " ";
        return emit_padded(S, prefix, word, strlen(word), p, 0);
    }
    spec[n++] = '%';
    if (p->flags & EC_FMT_MINUS) spec[n++] = '-';
    if (p->flags & EC_FMT_PLUS) spec[n++] = '+';
    if (p->flags & EC_FMT_SPACE) spec[n++] = ' ';
    if (p->flags & EC_FMT_ZERO) spec[n++] = '0';
    if (p->flags & EC_FMT_HASH) spec[n++] = '#';
    spec[n++] = '*';
    if (p->prec >= 0) {
        spec[n++] = '.';
        spec[n++] = '*';
    }
    spec[n++] = p->conv;
    spec[n] = '\0';
    {
        int w = p->width < 0 ? 0 : p->width;
        int pr = p->prec > 400 ? 400 : p->prec;
        if (w > 400) w = 400;
        if (p->prec >= 0) len = snprintf(body, sizeof body, spec, w, pr, x);
        else len = snprintf(body, sizeof body, spec, w, x);
    }
    if (len < 0) return -1;
    if ((size_t)len >= sizeof body) len = (int)sizeof body - 1;
    return put(S, body, (size_t)len);
}

/* Shortest representation that reads back as the same value, always with a
 * decimal point or exponent so it does not look like an integer. */
static int fmt_shortest(ec_State *S, double x, int is_f32) {
    char buf[64];
    int prec, exp10 = 0, len;
    if (isnan(x)) return put(S, "nan", 3);
    if (isinf(x)) return x < 0 ? put(S, "-inf", 4) : put(S, "inf", 3);
    if (x == 0) return signbit(x) ? put(S, "-0.0", 4) : put(S, "0.0", 3);
    for (prec = 1; prec <= 17; prec++) {
        double back;
        snprintf(buf, sizeof buf, "%.*e", prec - 1, x);
        back = strtod(buf, NULL);
        if (is_f32 ? (float)back == (float)x : back == x) break;
    }
    if (prec > 17) prec = 17;
    {
        const char *e = strchr(buf, 'e');
        if (e) exp10 = atoi(e + 1);
    }
    if (exp10 >= -5 && exp10 < 17) {
        int decimals = prec - 1 - exp10;
        if (decimals < 1) decimals = 1;
        len = snprintf(buf, sizeof buf, "%.*f", decimals, x);
    } else {
        len = snprintf(buf, sizeof buf, "%.*e", prec - 1, x);
    }
    if (len < 0) return -1;
    return put(S, buf, (size_t)len);
}

static int put_char(ec_State *S, uint32_t cp) {
    char b[4];
    return put(S, b, ec_utf8_encode(cp, b));
}

int ec_format_value(ec_State *S, ec_Value v, int kind) {
    char buf[32];
    int n;
    switch (kind) {
    case K_F32: return fmt_shortest(S, (double)v.f32, 1);
    case K_F64: return fmt_shortest(S, v.f64, 0);
    case K_BOOL: return v.u ? put(S, "true", 4) : put(S, "false", 5);
    case K_CHAR: return put_char(S, (uint32_t)v.u);
    case K_STR: {
        const ec_String *s = (const ec_String *)v.ref;
        return put(S, ec_str_data(s), ec_str_len(s));
    }
    default:
        if (ec_kind_is_signed(kind)) n = snprintf(buf, sizeof buf, "%lld", (long long)v.i);
        else n = snprintf(buf, sizeof buf, "%llu", (unsigned long long)v.u);
        return put(S, buf, (size_t)n);
    }
}

int ec_format_print(ec_State *S, const ec_Fmt *f, const ec_Value *args) {
    uint32_t i, ai = 0;
    for (i = 0; i < f->count; i++) {
        const ec_FmtPiece *p = &f->pieces[i];
        ec_Value v;
        int rc = 0;
        if (!p->is_arg) {
            if (put(S, p->text, p->len) != 0) return -1;
            continue;
        }
        v = args[ai++];
        switch (p->conv) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o':
            rc = fmt_int(S, p, v, p->kind);
            break;
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G':
            rc = fmt_float(S, p, p->kind == K_F32 ? (double)v.f32 : v.f64);
            break;
        case 's':
            if (p->kind == K_BOOL) {
                rc = emit_padded(S, "", v.u ? "true" : "false", v.u ? 4 : 5, p, 0);
            } else {
                const ec_String *s = (const ec_String *)v.ref;
                size_t len = ec_str_len(s);
                if (p->prec >= 0 && (size_t)p->prec < len) len = (size_t)p->prec;
                rc = emit_padded(S, "", ec_str_data(s), len, p, 0);
            }
            break;
        case 'c': {
            char b[4];
            size_t n = ec_utf8_encode((uint32_t)v.u, b);
            rc = emit_padded(S, "", b, n, p, 0);
            break;
        }
        default:
            break;
        }
        if (rc != 0) return -1;
    }
    return 0;
}
