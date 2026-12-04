/*
 * show.c - formats any value for the REPL ("value : type").
 *
 * The checker describes the value's type in a descriptor string (see the
 * grammar in sema/check.c, show_desc); this walks the value's slots along
 * it. Output is bounded: long arrays and deep nesting are elided.
 */
#include "api/state.h"
#include "front/lexer.h"
#include "vm/vm.h"

#include <stdio.h>
#include <string.h>

#define SHOW_MAX_OUT   4000 /* bytes of output before "..." */
#define SHOW_MAX_ELEMS 100  /* array elements shown */
#define SHOW_MAX_DEPTH 8    /* nested values shown */
#define SHOW_MAX_STRUCTS 64

typedef struct Show {
    ec_State   *S;
    const char *structs[SHOW_MAX_STRUCTS]; /* enclosing struct descriptors, for @k; */
    size_t      nstructs;
    int         err;  /* out of memory */
    int         full; /* output limit reached */
} Show;

static void out(Show *sh, const char *s, size_t n) {
    ec_State *S = sh->S;
    int err = 0;
    if (sh->err || sh->full) return;
    if (S->scratch.count + n > SHOW_MAX_OUT) {
        n = SHOW_MAX_OUT > S->scratch.count ? SHOW_MAX_OUT - S->scratch.count : 0;
        sh->full = 1;
    }
    EC_VEC_RESERVE(&S->alloc, &S->scratch, S->scratch.count + n + 4, &err);
    if (err) {
        sh->err = 1;
        return;
    }
    memcpy(S->scratch.items + S->scratch.count, s, n);
    S->scratch.count += n;
    if (sh->full) {
        memcpy(S->scratch.items + S->scratch.count, "...", 3);
        S->scratch.count += 3;
    }
}

static void outs(Show *sh, const char *s) {
    out(sh, s, strlen(s));
}

static void out_scalar(Show *sh, ec_Value v, int kind) {
    if (sh->err || sh->full) return;
    if (ec_format_value(sh->S, v, kind) != 0) sh->err = 1;
    if (sh->S->scratch.count > SHOW_MAX_OUT) {
        sh->S->scratch.count = SHOW_MAX_OUT;
        sh->full = 1;
        outs(sh, "");
    }
}

/* A character of a quoted string or char literal, escaped. */
static void out_escaped(Show *sh, uint32_t cp, char quote) {
    char buf[16];
    switch (cp) {
    case '\n': outs(sh, "\\n"); return;
    case '\t': outs(sh, "\\t"); return;
    case '\r': outs(sh, "\\r"); return;
    case '\0': outs(sh, "\\0"); return;
    case '\\': outs(sh, "\\\\"); return;
    default: break;
    }
    if (cp == (uint32_t)quote) {
        buf[0] = '\\';
        buf[1] = quote;
        out(sh, buf, 2);
    } else if (cp < 0x20 || cp == 0x7F) {
        snprintf(buf, sizeof buf, "\\x%02x", (unsigned)cp);
        outs(sh, buf);
    } else {
        out(sh, buf, ec_utf8_encode(cp, buf));
    }
}

/* Bytes as hexadecimal pairs: <41 ff>, abbreviated after 64 bytes. */
static void out_bytes(Show *sh, const ec_String *s) {
    static const char digits[] = "0123456789abcdef";
    const unsigned char *p = (const unsigned char *)ec_str_data(s);
    size_t n = ec_str_len(s), i;
    char buf[48];
    outs(sh, "<");
    for (i = 0; i < n && i < 64; i++) {
        char h[3];
        h[0] = i ? ' ' : '\0';
        h[1] = digits[p[i] >> 4];
        h[2] = digits[p[i] & 15];
        if (i) out(sh, h, 3);
        else out(sh, h + 1, 2);
    }
    if (n > 64) {
        snprintf(buf, sizeof buf, " ... (%zu bytes)", n);
        outs(sh, buf);
    }
    outs(sh, ">");
}

static void out_string(Show *sh, const ec_String *s) {
    const unsigned char *p = (const unsigned char *)ec_str_data(s);
    size_t n = ec_str_len(s), i = 0;
    outs(sh, "\"");
    while (i < n && !sh->full && !sh->err) {
        uint32_t cp;
        i += ec_utf8_decode(p + i, n - i, &cp);
        out_escaped(sh, cp, '"');
    }
    outs(sh, "\"");
}

static uint32_t read_uint(const char **d) {
    uint32_t v = 0;
    while (**d >= '0' && **d <= '9') v = v * 10 + (uint32_t)(*(*d)++ - '0');
    return v;
}

/* Skip one descriptor; returns the number of slots its value takes. */
static uint32_t skip(const char **d);

static uint32_t skip_struct(const char **d) {
    uint32_t n = 0;
    (*d)++; /* { */
    while (**d && **d != ';') (*d)++;
    if (**d) (*d)++;
    while (**d && **d != '}') {
        while (**d && **d != ':') (*d)++;
        if (**d) (*d)++;
        n += skip(d);
        if (**d == ',') (*d)++;
    }
    if (**d) (*d)++;
    return n;
}

static uint32_t skip(const char **d) {
    char c = **d;
    if (!c) return 0;
    switch (c) {
    case '{': return skip_struct(d);
    case 'e': {
        /* e N : (name = value ,){N}: exactly N members, so that another
         * descriptor may follow (a map's value after its key). */
        uint32_t n, i;
        (*d)++;
        n = read_uint(d);
        if (**d == ':') (*d)++;
        for (i = 0; i < n && **d; i++) {
            while (**d && **d != ',') (*d)++;
            if (**d) (*d)++;
        }
        return 1;
    }
    case '@': case 'o':
        while (**d && **d != ';') (*d)++;
        if (**d) (*d)++;
        return c == '@' ? 0 : 1; /* @k; is only used behind a pointer or array */
    case '[': {
        uint32_t len;
        (*d)++;
        if (**d == ']') {
            (*d)++;
            skip(d);
            return 3;
        }
        if (**d == '.') {
            *d += 2;
            skip(d);
            return 1;
        }
        len = read_uint(d);
        if (**d) (*d)++;
        return len * skip(d);
    }
    case '*':
        (*d)++;
        skip(d);
        return 2;
    case 'm':
        (*d)++;
        skip(d);
        skip(d);
        return 1;
    default:
        (*d)++;
        return 1;
    }
}

/* Slots of the value described at d (without moving d). */
static uint32_t slots_of(Show *sh, const char *d) {
    if (*d == '@') {
        uint32_t k;
        d++;
        k = read_uint(&d);
        if (k >= sh->nstructs) return 0;
        d = sh->structs[sh->nstructs - 1 - k];
    }
    return skip(&d);
}

static void show(Show *sh, const char **d, const ec_Value *v, int depth);

static void show_elems(Show *sh, const char *elem, const ec_Value *data, uint64_t n, int depth) {
    uint32_t esz = slots_of(sh, elem);
    uint64_t i;
    outs(sh, "{");
    for (i = 0; i < n && !sh->full && !sh->err; i++) {
        const char *e = elem;
        if (i) outs(sh, ", ");
        if (i == SHOW_MAX_ELEMS) {
            outs(sh, "...");
            break;
        }
        show(sh, &e, data + i * esz, depth + 1);
    }
    outs(sh, "}");
}

static void show(Show *sh, const char **d, const ec_Value *v, int depth) {
    char c = **d;
    if (sh->err || sh->full) {
        skip(d);
        return;
    }
    switch (c) {
    case 'a': (*d)++; out_scalar(sh, *v, K_I8); return;
    case 'h': (*d)++; out_scalar(sh, *v, K_I16); return;
    case 'i': (*d)++; out_scalar(sh, *v, K_I32); return;
    case 'l': (*d)++; out_scalar(sh, *v, K_I64); return;
    case 'y': (*d)++; out_scalar(sh, *v, K_U8); return;
    case 't': (*d)++; out_scalar(sh, *v, K_U16); return;
    case 'u': (*d)++; out_scalar(sh, *v, K_U32); return;
    case 'U': (*d)++; out_scalar(sh, *v, K_U64); return;
    case 'f': (*d)++; out_scalar(sh, *v, K_F32); return;
    case 'd': (*d)++; out_scalar(sh, *v, K_F64); return;
    case 'b': (*d)++; out_scalar(sh, *v, K_BOOL); return;
    case 's': (*d)++; out_string(sh, (const ec_String *)v->ref); return;
    case 'x': (*d)++; out_bytes(sh, (const ec_String *)v->ref); return;
    case 'c':
        (*d)++;
        outs(sh, "'");
        out_escaped(sh, (uint32_t)v->u, '\'');
        outs(sh, "'");
        return;
    case 'F': {
        const ec_Func *f = (const ec_Func *)v->ref;
        (*d)++;
        if (!f) outs(sh, "NULL");
        else {
            outs(sh, "&");
            outs(sh, f->name);
        }
        return;
    }
    case 'B': (*d)++; outs(sh, "<buffer>"); return;
    case 'v': (*d)++; return;
    case 'e': {
        /* e N : name=value, ... */
        int64_t val = v->i;
        uint32_t i, n;
        int found = 0;
        (*d)++;
        n = read_uint(d);
        if (**d == ':') (*d)++;
        for (i = 0; i < n; i++) {
            const char *name = *d;
            size_t len;
            long long mv;
            while (**d && **d != '=') (*d)++;
            len = (size_t)(*d - name);
            if (**d) (*d)++;
            mv = 0;
            {
                int neg = **d == '-';
                if (neg) (*d)++;
                mv = (long long)read_uint(d); /* member values fit in int32 */
                if (neg) mv = -mv;
            }
            if (**d == ',') (*d)++;
            if (!found && mv == val) {
                out(sh, name, len);
                found = 1;
            }
        }
        if (!found) out_scalar(sh, *v, K_I32);
        return;
    }
    case 'o': {
        skip(d);
        outs(sh, "<value>"); /* opaque values only appear behind pointers */
        return;
    }
    case '@': {
        const char *target;
        uint32_t k;
        (*d)++;
        k = read_uint(d);
        if (**d == ';') (*d)++;
        if (k >= sh->nstructs) {
            outs(sh, "?");
            return;
        }
        target = sh->structs[sh->nstructs - 1 - k];
        show(sh, &target, v, depth);
        return;
    }
    case '{': {
        const char *start = *d, *name;
        size_t namelen, off = 0;
        int first = 1;
        (*d)++;
        name = *d;
        while (**d && **d != ';') (*d)++;
        namelen = (size_t)(*d - name);
        if (**d) (*d)++;
        if (depth >= SHOW_MAX_DEPTH) {
            out(sh, name, namelen);
            outs(sh, "{...}");
            *d = start;
            skip(d);
            return;
        }
        if (sh->nstructs < SHOW_MAX_STRUCTS) sh->structs[sh->nstructs++] = start;
        out(sh, name, namelen);
        outs(sh, "{");
        while (**d && **d != '}') {
            const char *fname = *d;
            size_t flen;
            while (**d && **d != ':') (*d)++;
            flen = (size_t)(*d - fname);
            if (**d) (*d)++;
            outs(sh, first ? " ." : ", .");
            first = 0;
            out(sh, fname, flen);
            outs(sh, " = ");
            {
                uint32_t n = slots_of(sh, *d);
                show(sh, d, v + off, depth + 1);
                off += n;
            }
            if (**d == ',') (*d)++;
        }
        if (**d) (*d)++;
        outs(sh, first ? "}" : " }");
        if (sh->nstructs && sh->structs[sh->nstructs - 1] == start) sh->nstructs--;
        return;
    }
    case '[': {
        (*d)++;
        if (**d == ']') {
            /* slice {buf, offset, len} */
            const char *elem;
            const ec_Dyn *buf = (const ec_Dyn *)v[0].ref;
            (*d)++;
            elem = *d;
            skip(d);
            if (depth >= SHOW_MAX_DEPTH) {
                outs(sh, "{...}");
                return;
            }
            /* The elements may no longer exist: the dynamic array it views shrank. */
            if (buf && (uint64_t)v[1].i + (uint64_t)v[2].i * slots_of(sh, elem) >
                           (uint64_t)buf->len * buf->esz) {
                outs(sh, "<no longer exists>");
                return;
            }
            show_elems(sh, elem, buf ? buf->data + v[1].i : NULL, buf ? (uint64_t)v[2].i : 0,
                       depth);
            return;
        }
        if (**d == '.') {
            const char *elem;
            const ec_Dyn *arr = (const ec_Dyn *)v->ref;
            *d += 2; /* .] */
            elem = *d;
            skip(d);
            if (depth >= SHOW_MAX_DEPTH) {
                outs(sh, "{...}");
                return;
            }
            show_elems(sh, elem, arr ? arr->data : NULL, arr ? arr->len : 0, depth);
            return;
        }
        {
            uint32_t len = read_uint(d);
            const char *elem;
            if (**d == ']') (*d)++;
            elem = *d;
            skip(d);
            if (depth >= SHOW_MAX_DEPTH) {
                outs(sh, "{...}");
                return;
            }
            show_elems(sh, elem, v, len, depth);
        }
        return;
    }
    case 'm': {
        /* {key: value, ...} in insertion order */
        const ec_Map *m = (const ec_Map *)v->ref;
        const char *kd, *vd;
        uint32_t e, shown = 0;
        (*d)++;
        kd = *d;
        skip(d);
        vd = *d;
        skip(d);
        if (!m || !m->ents) {
            outs(sh, "{}");
            return;
        }
        if (depth >= SHOW_MAX_DEPTH) {
            outs(sh, "{...}");
            return;
        }
        outs(sh, "{");
        for (e = ec_map_next(m, 0); e < m->ents->len && !sh->full && !sh->err;
             e = ec_map_next(m, e + 1)) {
            const ec_Value *ent = m->ents->data + (size_t)e * m->ents->esz;
            const char *k = kd, *val = vd;
            if (shown) outs(sh, ", ");
            if (shown == SHOW_MAX_ELEMS) {
                outs(sh, "...");
                break;
            }
            show(sh, &k, ent, depth + 1);
            outs(sh, ": ");
            show(sh, &val, ent + 1, depth + 1);
            shown++;
        }
        outs(sh, "}");
        return;
    }
    case '*': {
        const ec_Obj *obj = (const ec_Obj *)v[0].ref;
        const char *elem;
        (*d)++;
        elem = *d;
        skip(d);
        if (!obj) {
            outs(sh, "NULL");
        } else if (obj->kind == OBJ_HANDLE || *elem == 'o') {
            const char *name = elem + 1, *end = strchr(name, ';');
            outs(sh, "<");
            if (*elem == 'o' && end) out(sh, name, (size_t)(end - name));
            else outs(sh, "handle");
            outs(sh, obj->kind == OBJ_HANDLE && ((const ec_Handle *)obj)->closed ? " (closed)>"
                                                                                 : ">");
        } else if (obj->kind != OBJ_DYN) {
            outs(sh, "<pointer>");
        } else if (depth >= SHOW_MAX_DEPTH) {
            outs(sh, "&...");
        } else {
            const ec_Dyn *dyn = (const ec_Dyn *)obj;
            const char *e = elem;
            if ((uint64_t)v[1].i + slots_of(sh, elem) > (uint64_t)dyn->len * dyn->esz) {
                outs(sh, "<no longer exists>");
                return;
            }
            outs(sh, "&");
            show(sh, &e, dyn->data + v[1].i, depth + 1);
        }
        return;
    }
    default:
        (*d)++;
        outs(sh, "?");
        return;
    }
}

int ec_show_value(ec_State *S, const char *desc, const ec_Value *v) {
    Show sh;
    const char *nl = strchr(desc, '\n');
    memset(&sh, 0, sizeof sh);
    sh.S = S;
    if (!nl) return 0;
    out(&sh, desc, (size_t)(nl - desc + 1)); /* the type name */
    desc = nl + 1;
    show(&sh, &desc, v, 0);
    return sh.err ? -1 : 0;
}

void ec_show_short(ec_State *S, const char *desc, const ec_Value *v, char *buf, size_t n) {
    Show sh;
    const char *nl = strchr(desc, '\n');
    size_t start = S->scratch.count, len;
    if (!n) return;
    buf[0] = '\0';
    memset(&sh, 0, sizeof sh);
    sh.S = S;
    desc = nl ? nl + 1 : desc;
    show(&sh, &desc, v, SHOW_MAX_DEPTH - 1);
    len = S->scratch.count - start;
    if (len >= n) {
        /* Cut at a character boundary and mark the cut. */
        len = n > 4 ? n - 4 : 0;
        while (len > 0 && ((unsigned char)S->scratch.items[start + len] & 0xC0) == 0x80) len--;
        memcpy(buf, S->scratch.items + start, len);
        memcpy(buf + len, "...", n > 4 ? 4 : 1);
        if (n <= 4) buf[0] = '\0';
    } else {
        memcpy(buf, S->scratch.items + start, len);
        buf[len] = '\0';
    }
    S->scratch.count = start;
}
