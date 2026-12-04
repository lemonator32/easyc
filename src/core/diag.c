#include "core/diag.h"

#include <stdio.h>
#include <string.h>

/* ---- collection --------------------------------------------------------- */

void ec_diag_init(ec_DiagList *L, ec_Alloc *A) {
    L->A = A;
    L->items = NULL;
    L->count = 0;
    L->cap = 0;
    L->error_count = 0;
}

void ec_diag_clear(ec_DiagList *L) {
    size_t i;
    for (i = 0; i < L->count; i++) {
        ec_mem_free_str(L->A, (char *)L->items[i].file);
        ec_mem_free_str(L->A, (char *)L->items[i].message);
    }
    L->count = 0;
    L->error_count = 0;
}

void ec_diag_free(ec_DiagList *L) {
    ec_diag_clear(L);
    ec_mem_free(L->A, L->items, L->cap * sizeof *L->items);
    L->items = NULL;
    L->cap = 0;
}

void ec_diag_truncate(ec_DiagList *L, size_t count) {
    while (L->count > count) {
        ec_Diagnostic *d = &L->items[--L->count];
        if (d->severity == EC_SEV_ERROR) L->error_count--;
        ec_mem_free_str(L->A, (char *)d->file);
        ec_mem_free_str(L->A, (char *)d->message);
    }
}

static char *format_message(ec_Alloc *A, const char *fmt, va_list ap) {
    va_list ap2;
    int n;
    char *s;

    va_copy(ap2, ap);
    n = vsnprintf(NULL, 0, fmt, ap2);
    va_end(ap2);
    if (n < 0) return ec_mem_strdup(A, fmt);

    s = (char *)ec_mem_alloc(A, (size_t)n + 1);
    if (!s) return NULL;
    vsnprintf(s, (size_t)n + 1, fmt, ap);
    return s;
}

int ec_diag_addv(ec_DiagList *L, ec_Severity sev, const char *file, uint32_t line, uint32_t col,
                 uint32_t end_line, uint32_t end_col, const char *fmt, va_list ap) {
    ec_Diagnostic *d;
    char *msg;
    char *file_copy = NULL;

    if (L->count == L->cap) {
        size_t ncap = L->cap ? L->cap * 2 : 8;
        ec_Diagnostic *items = (ec_Diagnostic *)ec_mem_realloc_array(L->A, L->items, L->cap, ncap,
                                                                     sizeof *items);
        if (!items) return -1;
        L->items = items;
        L->cap = ncap;
    }

    msg = format_message(L->A, fmt, ap);
    if (!msg) return -1;
    if (file) {
        file_copy = ec_mem_strdup(L->A, file);
        if (!file_copy) {
            ec_mem_free_str(L->A, msg);
            return -1;
        }
    }

    d = &L->items[L->count++];
    d->severity = sev;
    d->file = file_copy;
    d->line = line;
    d->col = col;
    d->end_line = end_line;
    d->end_col = end_col;
    d->message = msg;
    if (sev == EC_SEV_ERROR) L->error_count++;
    return 0;
}

int ec_diag_add(ec_DiagList *L, ec_Severity sev, const char *file, uint32_t line, uint32_t col,
                uint32_t end_line, uint32_t end_col, const char *fmt, ...) {
    va_list ap;
    int rc;
    va_start(ap, fmt);
    rc = ec_diag_addv(L, sev, file, line, col, end_line, end_col, fmt, ap);
    va_end(ap);
    return rc;
}

/* ---- rendering ---------------------------------------------------------- */

#define ANSI_RESET   "\x1b[0m"
#define ANSI_BOLD    "\x1b[1m"
#define ANSI_RED     "\x1b[1;31m"
#define ANSI_MAGENTA "\x1b[1;35m"
#define ANSI_CYAN    "\x1b[1;36m"
#define ANSI_GREEN   "\x1b[1;32m"

/* Bounded writer with snprintf semantics: counts everything, stores what fits. */
typedef struct Out {
    char  *buf;
    size_t cap;
    size_t len;
} Out;

static void out_bytes(Out *o, const char *s, size_t n) {
    if (o->len < o->cap) {
        size_t room = o->cap - o->len;
        memcpy(o->buf + o->len, s, n < room ? n : room);
    }
    o->len += n;
}

static void out_str(Out *o, const char *s) {
    out_bytes(o, s, strlen(s));
}

static void out_char(Out *o, char c) {
    out_bytes(o, &c, 1);
}

static void out_repeat(Out *o, char c, size_t n) {
    while (n--) out_char(o, c);
}

static void out_u32(Out *o, uint32_t v) {
    char tmp[10];
    size_t i = sizeof tmp;
    do {
        tmp[--i] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    out_bytes(o, tmp + i, sizeof tmp - i);
}

static size_t u32_digits(uint32_t v) {
    size_t n = 1;
    while (v >= 10) {
        v /= 10;
        n++;
    }
    return n;
}

static const char *severity_name(ec_Severity s) {
    switch (s) {
    case EC_SEV_ERROR: return "error";
    case EC_SEV_WARNING: return "warning";
    case EC_SEV_NOTE: return "note";
    }
    return "error";
}

static const char *severity_color(ec_Severity s) {
    switch (s) {
    case EC_SEV_ERROR: return ANSI_RED;
    case EC_SEV_WARNING: return ANSI_MAGENTA;
    case EC_SEV_NOTE: return ANSI_CYAN;
    }
    return ANSI_RED;
}

static int is_utf8_cont(char c) {
    return ((unsigned char)c & 0xC0u) == 0x80u;
}

/* Advance from byte index i past one code point, bounded by end. */
static size_t next_cp(const char *s, size_t i, size_t end) {
    i++;
    while (i < end && is_utf8_cont(s[i])) i++;
    return i;
}

/* Locate 1-based `line` in src. Returns 0 if src has fewer lines. */
static int find_line(const char *src, size_t len, uint32_t line, size_t *start, size_t *end) {
    size_t pos = 0;
    uint32_t cur = 1;
    const char *nl;
    size_t e;

    while (cur < line) {
        nl = (const char *)memchr(src + pos, '\n', len - pos);
        if (!nl) return 0;
        pos = (size_t)(nl - src) + 1;
        cur++;
    }
    nl = (const char *)memchr(src + pos, '\n', len - pos);
    e = nl ? (size_t)(nl - src) : len;
    if (e > pos && src[e - 1] == '\r') e--;
    *start = pos;
    *end = e;
    return 1;
}

static void render_snippet(Out *o, const ec_Diagnostic *d, const char *src, size_t len,
                           int color) {
    size_t start = 0, end = 0, i, width, rem, tildes;
    uint32_t cp;

    if (!find_line(src, len, d->line, &start, &end)) return;
    width = u32_digits(d->line);

    /* " 12 | source text" */
    out_char(o, ' ');
    out_u32(o, d->line);
    out_str(o, " | ");
    out_bytes(o, src + start, end - start);
    out_char(o, '\n');

    if (d->col == 0) return;

    /* "    |     ^~~~" ; mirror tabs so the caret lines up */
    out_repeat(o, ' ', width + 1);
    out_str(o, " | ");
    i = start;
    cp = 1;
    while (i < end && cp < d->col) {
        out_char(o, src[i] == '\t' ? '\t' : ' ');
        i = next_cp(src, i, end);
        cp++;
    }
    if (cp < d->col) out_char(o, ' '); /* column just past the end of the line */

    rem = 0;
    {
        size_t j = i;
        while (j < end) {
            j = next_cp(src, j, end);
            rem++;
        }
    }
    if (d->end_line == d->line && d->end_col > d->col) {
        tildes = (size_t)(d->end_col - d->col) - 1;
    } else if (d->end_line > d->line) {
        tildes = rem; /* clipped below */
    } else {
        tildes = 0;
    }
    if (rem == 0) tildes = 0;
    else if (tildes > rem - 1) tildes = rem - 1;

    if (color) out_str(o, ANSI_GREEN);
    out_char(o, '^');
    out_repeat(o, '~', tildes);
    if (color) out_str(o, ANSI_RESET);
    out_char(o, '\n');
}

size_t ec_diag_format(const ec_Diagnostic *d, const char *src, size_t src_len, unsigned flags,
                      char *buf, size_t buf_size) {
    Out o;
    int color = (flags & EC_FORMAT_COLOR) != 0;

    o.buf = buf;
    o.cap = buf ? buf_size : 0;
    o.len = 0;

    if (color) out_str(&o, ANSI_BOLD);
    out_str(&o, d->file ? d->file : "<input>");
    if (d->line) {
        out_char(&o, ':');
        out_u32(&o, d->line);
        if (d->col) {
            out_char(&o, ':');
            out_u32(&o, d->col);
        }
    }
    out_str(&o, ": ");
    if (color) out_str(&o, severity_color(d->severity));
    out_str(&o, severity_name(d->severity));
    out_char(&o, ':');
    if (color) out_str(&o, ANSI_RESET ANSI_BOLD);
    out_char(&o, ' ');
    out_str(&o, d->message ? d->message : "");
    if (color) out_str(&o, ANSI_RESET);
    out_char(&o, '\n');

    if (src && d->line && !(flags & EC_FORMAT_NO_SNIPPET)) {
        render_snippet(&o, d, src, src_len, color);
    }

    if (o.cap) o.buf[o.len < o.cap ? o.len : o.cap - 1] = '\0';
    return o.len;
}
