#include "front/lexer.h"

#include "core/utf8.h"

#include <string.h>

static const char *const token_descs[] = {
#define EC_TK_DESC(name, desc) desc,
    EC_TOKEN_LIST(EC_TK_DESC)
#undef EC_TK_DESC
};

const char *ec_token_desc(int kind) {
    if (kind < 0 || kind >= EC_TK__COUNT) return "token";
    return token_descs[kind];
}

/* ---- lexer state -------------------------------------------------------- */

typedef struct Lx {
    const char    *src;
    size_t         len, pos;
    uint32_t       line, col;
    int            line_start;
    ec_DiagList   *diags;
    const char    *file;
    ec_Arena      *arena;
    ec_TokenArray *out;
    int            oom;
    /* scratch buffer for decoding string literals */
    char          *buf;
    size_t         buf_len, buf_cap;
} Lx;

typedef struct Pos {
    size_t   off;
    uint32_t line, col;
} Pos;

static Pos here(const Lx *L) {
    Pos p;
    p.off = L->pos;
    p.line = L->line;
    p.col = L->col;
    return p;
}

static int peek(const Lx *L, size_t ahead) {
    size_t i = L->pos + ahead;
    return i < L->len ? (unsigned char)L->src[i] : -1;
}

static void advance(Lx *L) {
    unsigned char c = (unsigned char)L->src[L->pos++];
    if (c == '\n') {
        L->line++;
        L->col = 1;
        L->line_start = 1;
    } else if (!ec_utf8_is_cont(c)) {
        L->col++;
    }
}

static void advance_n(Lx *L, size_t n) {
    while (n-- && L->pos < L->len) advance(L);
}

static void error_at(Lx *L, Pos start, Pos end, const char *fmt, const char *arg) {
    uint32_t el = end.line, ec = end.col;
    if (end.off <= start.off) el = ec = 0;
    if (ec_diag_add(L->diags, EC_SEV_ERROR, L->file, start.line, start.col, el, ec, fmt, arg) != 0)
        L->oom = 1;
}

static ec_Token *push(Lx *L, int kind, Pos start) {
    ec_TokenArray *T = L->out;
    ec_Token *t;
    if (T->count == T->cap) {
        size_t ncap = T->cap ? T->cap * 2 : 256;
        ec_Token *items =
            (ec_Token *)ec_mem_realloc_array(T->A, T->items, T->cap, ncap, sizeof *items);
        if (!items) {
            L->oom = 1;
            return NULL;
        }
        T->items = items;
        T->cap = ncap;
    }
    t = &T->items[T->count++];
    memset(t, 0, sizeof *t);
    t->kind = (uint16_t)kind;
    t->flags = (uint16_t)(L->line_start ? EC_TOKF_LINE_START : 0);
    t->off = (uint32_t)start.off;
    t->len = (uint32_t)(L->pos - start.off);
    t->span.line = start.line;
    t->span.col = start.col;
    t->span.end_line = L->line;
    t->span.end_col = L->col;
    L->line_start = 0;
    return t;
}

static int buf_put(Lx *L, const char *s, size_t n) {
    if (L->buf_len + n > L->buf_cap) {
        size_t ncap = L->buf_cap ? L->buf_cap : 64;
        char *nb;
        while (ncap < L->buf_len + n) ncap *= 2;
        nb = (char *)ec_mem_realloc(L->out->A, L->buf, L->buf_cap, ncap);
        if (!nb) {
            L->oom = 1;
            return -1;
        }
        L->buf = nb;
        L->buf_cap = ncap;
    }
    memcpy(L->buf + L->buf_len, s, n);
    L->buf_len += n;
    return 0;
}

/* ---- character classes -------------------------------------------------- */

static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int is_alnum(int c) { return is_alpha(c) || is_digit(c); }

static int hex_val(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* ---- UTF-8 validation pre-pass ------------------------------------------ */

static void validate_utf8(Lx *L) {
    const unsigned char *s = (const unsigned char *)L->src;
    size_t i = 0;
    uint32_t line = 1, col = 1;
    while (i < L->len) {
        uint32_t cp;
        int n;
        if (s[i] < 0x80) {
            if (s[i] == '\n') {
                line++;
                col = 1;
            } else {
                col++;
            }
            i++;
            continue;
        }
        n = ec_utf8_decode(s + i, L->len - i, &cp);
        if (n == 0) {
            if (ec_diag_add(L->diags, EC_SEV_ERROR, L->file, line, col, 0, 0,
                            "invalid UTF-8 byte 0x%02X", (unsigned)s[i]) != 0)
                L->oom = 1;
            /* one error per bad sequence: skip its continuation bytes */
            n = 1;
            while (i + (size_t)n < L->len && ec_utf8_is_cont(s[i + (size_t)n])) n++;
        }
        i += (size_t)n;
        col++;
    }
}

/* ---- whitespace and comments -------------------------------------------- */

static void skip_trivia(Lx *L) {
    for (;;) {
        int c = peek(L, 0);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v') {
            advance(L);
        } else if (c == '/' && peek(L, 1) == '/') {
            while (L->pos < L->len && L->src[L->pos] != '\n') advance(L);
        } else if (c == '/' && peek(L, 1) == '*') {
            Pos start = here(L);
            advance_n(L, 2);
            for (;;) {
                if (L->pos >= L->len) {
                    Pos end = start;
                    end.off = start.off + 2;
                    end.col = start.col + 2;
                    error_at(L, start, end, "%s", "unterminated block comment");
                    L->out->incomplete = 1;
                    return;
                }
                if (L->src[L->pos] == '*' && peek(L, 1) == '/') {
                    advance_n(L, 2);
                    break;
                }
                advance(L);
            }
        } else {
            return;
        }
    }
}

/* ---- identifiers and keywords ------------------------------------------- */

static int keyword_kind(const char *s, size_t n) {
    int k;
    for (k = EC_TK_FIRST_KEYWORD; k < EC_TK__COUNT; k++) {
        const char *d = token_descs[k]; /* "'let'" */
        if (strncmp(d + 1, s, n) == 0 && d[n + 1] == '\'' && d[n + 2] == '\0') return k;
    }
    return EC_TK_IDENT;
}

static void lex_ident(Lx *L, Pos start) {
    int kind;
    while (is_alnum(peek(L, 0))) advance(L);
    kind = keyword_kind(L->src + start.off, L->pos - start.off);
    if (kind == EC_TK_IDENT && peek(L, 0) == '!' && peek(L, 1) != '=') {
        advance(L);
        kind = EC_TK_MACRO;
    }
    push(L, kind, start);
}

/* ---- numbers ------------------------------------------------------------ */

/* Reject '_' that is doubled, trailing, or next to a non-digit. */
static int underscores_ok(const char *s, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        if (s[i] != '_') continue;
        if (i == 0 || i + 1 == n) return 0;
        if (!is_alnum((unsigned char)s[i - 1]) || s[i - 1] == '_') return 0;
        if (!is_alnum((unsigned char)s[i + 1])) return 0;
        if (s[i - 1] == 'x' || s[i - 1] == 'X' || s[i - 1] == 'b' || s[i - 1] == 'B') {
            if (i == 2 && s[0] == '0') return 0; /* 0x_1 */
        }
        if (s[i - 1] == 'e' || s[i - 1] == 'E' || s[i + 1] == 'e' || s[i + 1] == 'E') {
            /* decimal only: 1_e5 / 1e_5; hex digits e/E are fine */
            if (!(n > 1 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))) return 0;
        }
    }
    return 1;
}

static void lex_number(Lx *L, Pos start) {
    int base = 10, is_float = 0, bad = 0;
    size_t digits_start;
    ec_Token *t;

    if (peek(L, 0) == '0' && (peek(L, 1) == 'x' || peek(L, 1) == 'X')) {
        base = 16;
        advance_n(L, 2);
    } else if (peek(L, 0) == '0' && (peek(L, 1) == 'b' || peek(L, 1) == 'B')) {
        base = 2;
        advance_n(L, 2);
    }
    digits_start = L->pos;

    if (base != 10) {
        while (is_alnum(peek(L, 0))) advance(L);
    } else {
        while (is_digit(peek(L, 0)) || peek(L, 0) == '_') advance(L);
        if (peek(L, 0) == '.' && is_digit(peek(L, 1))) {
            is_float = 1;
            advance(L);
            while (is_digit(peek(L, 0)) || peek(L, 0) == '_') advance(L);
        }
        if ((peek(L, 0) == 'e' || peek(L, 0) == 'E') &&
            (is_digit(peek(L, 1)) ||
             ((peek(L, 1) == '+' || peek(L, 1) == '-') && is_digit(peek(L, 2))))) {
            is_float = 1;
            advance_n(L, 2);
            while (is_digit(peek(L, 0)) || peek(L, 0) == '_') advance(L);
        }
        if (is_alnum(peek(L, 0))) {
            Pos sfx = here(L);
            while (is_alnum(peek(L, 0))) advance(L);
            {
                char tmp[64];
                size_t n = L->pos - sfx.off;
                if (n > sizeof tmp - 1) n = sizeof tmp - 1;
                memcpy(tmp, L->src + sfx.off, n);
                tmp[n] = '\0';
                error_at(L, sfx, here(L), "invalid suffix '%s' on number", tmp);
            }
            push(L, EC_TK_ERROR, start);
            return;
        }
    }

    {
        const char *s = L->src + start.off;
        size_t n = L->pos - start.off;
        size_t i;

        if (L->pos == digits_start) {
            error_at(L, start, here(L), "%s",
                     base == 16 ? "hexadecimal literal has no digits"
                                : "binary literal has no digits");
            bad = 1;
        } else if (!underscores_ok(s, n)) {
            error_at(L, start, here(L), "%s", "misplaced '_' in number");
            bad = 1;
        }

        if (!bad && is_float) {
            char *text = (char *)ec_arena_alloc(L->arena, n + 1);
            size_t m = 0;
            if (!text) {
                L->oom = 1;
                return;
            }
            for (i = 0; i < n; i++)
                if (s[i] != '_') text[m++] = s[i];
            text[m] = '\0';
            t = push(L, EC_TK_FLOAT, start);
            if (t) {
                t->v.str.s = text;
                t->v.str.n = m;
            }
            return;
        }

        if (!bad) {
            uint64_t v = 0;
            for (i = (size_t)(digits_start - start.off); i < n; i++) {
                int d;
                if (s[i] == '_') continue;
                d = hex_val((unsigned char)s[i]);
                if (d < 0 || d >= base) {
                    char tmp[2];
                    Pos p = start;
                    p.off += i;
                    p.col += (uint32_t)i;
                    tmp[0] = s[i];
                    tmp[1] = '\0';
                    error_at(L, p, p, base == 16 ? "invalid digit '%s' in hexadecimal literal"
                                                 : "invalid digit '%s' in binary literal",
                             tmp);
                    bad = 1;
                    break;
                }
                if (v > (UINT64_MAX - (uint64_t)d) / (uint64_t)base) {
                    error_at(L, start, here(L), "%s", "integer literal is too large");
                    bad = 1;
                    break;
                }
                v = v * (uint64_t)base + (uint64_t)d;
            }
            if (!bad) {
                t = push(L, EC_TK_INT, start);
                if (t) t->v.i = v;
                return;
            }
        }
        push(L, EC_TK_ERROR, start);
    }
}

/* ---- string and char literals ------------------------------------------- */

/* Decode the escape at L->pos (which is the backslash). Returns the code
 * point, or -1 after reporting an error. Always consumes at least the
 * backslash and one more character (if present). */
static long lex_escape(Lx *L) {
    Pos start = here(L);
    int c;
    advance(L); /* backslash */
    c = peek(L, 0);
    switch (c) {
    case 'n': advance(L); return '\n';
    case 't': advance(L); return '\t';
    case 'r': advance(L); return '\r';
    case '0': advance(L); return 0;
    case '\\': advance(L); return '\\';
    case '"': advance(L); return '"';
    case '\'': advance(L); return '\'';
    case 'x': {
        int h1, h2;
        advance(L);
        h1 = hex_val(peek(L, 0));
        h2 = h1 >= 0 ? hex_val(peek(L, 1)) : -1;
        if (h1 < 0 || h2 < 0) {
            error_at(L, start, here(L), "%s", "'\\x' must be followed by two hex digits");
            return -1;
        }
        advance_n(L, 2);
        if (h1 * 16 + h2 > 0x7F) {
            error_at(L, start, here(L), "%s",
                     "'\\x' escapes are limited to 00-7F; use '\\u{...}' for other characters");
            return -1;
        }
        return h1 * 16 + h2;
    }
    case 'u': {
        unsigned long v = 0;
        int n = 0;
        advance(L);
        if (peek(L, 0) != '{') {
            error_at(L, start, here(L), "%s", "expected '{' after '\\u'");
            return -1;
        }
        advance(L);
        while (hex_val(peek(L, 0)) >= 0 && n < 7) {
            v = v * 16 + (unsigned long)hex_val(peek(L, 0));
            advance(L);
            n++;
        }
        if (peek(L, 0) != '}' || n == 0 || n > 6) {
            while (L->pos < L->len && peek(L, 0) != '}' && peek(L, 0) != '\n' &&
                   peek(L, 0) != '"' && peek(L, 0) != '\'')
                advance(L);
            if (peek(L, 0) == '}') advance(L);
            error_at(L, start, here(L), "%s", "'\\u{...}' needs 1 to 6 hex digits");
            return -1;
        }
        advance(L);
        if (v > 0x10FFFFul || (v >= 0xD800ul && v <= 0xDFFFul)) {
            error_at(L, start, here(L), "%s", "'\\u{...}' is not a valid Unicode scalar value");
            return -1;
        }
        return (long)v;
    }
    default:
        if (c < 0 || c == '\n') {
            error_at(L, start, here(L), "%s", "incomplete escape sequence");
        } else {
            char tmp[5] = {0};
            uint32_t cp;
            int n = ec_utf8_decode((const unsigned char *)L->src + L->pos, L->len - L->pos, &cp);
            if (n <= 0) n = 1;
            memcpy(tmp, L->src + L->pos, (size_t)n);
            advance_n(L, (size_t)n);
            error_at(L, start, here(L), "unknown escape sequence '\\%s'", tmp);
        }
        return -1;
    }
}

/* Consume one literal character (escape or raw code point) inside quotes.
 * Returns the code point, or -1 on a reported error, -2 on invalid UTF-8
 * (already reported by the pre-pass). */
static long lex_literal_char(Lx *L) {
    uint32_t cp;
    int n;
    if (peek(L, 0) == '\\') return lex_escape(L);
    n = ec_utf8_decode((const unsigned char *)L->src + L->pos, L->len - L->pos, &cp);
    if (n == 0) {
        advance(L);
        while (L->pos < L->len && ec_utf8_is_cont((unsigned char)L->src[L->pos])) advance(L);
        return -2;
    }
    advance_n(L, (size_t)n);
    return (long)cp;
}

static void lex_string(Lx *L, Pos start) {
    int bad = 0;
    ec_Token *t;
    char *s;

    advance(L); /* opening quote */
    L->buf_len = 0;
    for (;;) {
        int c = peek(L, 0);
        long cp;
        char enc[4];
        if (c < 0 || c == '\n') {
            Pos end = start;
            end.off++;
            end.col++;
            error_at(L, start, end, "%s", "unterminated string literal");
            push(L, EC_TK_ERROR, start);
            return;
        }
        if (c == '"') {
            advance(L);
            break;
        }
        cp = lex_literal_char(L);
        if (cp < 0) {
            bad = 1;
            continue;
        }
        if (buf_put(L, enc, (size_t)ec_utf8_encode((uint32_t)cp, enc)) != 0) return;
    }

    if (bad) {
        push(L, EC_TK_ERROR, start);
        return;
    }
    s = ec_arena_strndup(L->arena, L->buf ? L->buf : "", L->buf_len);
    if (!s) {
        L->oom = 1;
        return;
    }
    t = push(L, EC_TK_STRING, start);
    if (t) {
        t->v.str.s = s;
        t->v.str.n = L->buf_len;
    }
}

static void lex_char(Lx *L, Pos start) {
    long cp = -1;
    int count = 0, bad = 0;
    ec_Token *t;

    advance(L); /* opening quote */
    for (;;) {
        int c = peek(L, 0);
        long v;
        if (c < 0 || c == '\n') {
            Pos end = start;
            end.off++;
            end.col++;
            error_at(L, start, end, "%s", "unterminated character literal");
            push(L, EC_TK_ERROR, start);
            return;
        }
        if (c == '\'') {
            advance(L);
            break;
        }
        v = lex_literal_char(L);
        if (v < 0) bad = 1;
        else if (count == 0) cp = v;
        count++;
    }

    if (!bad && count != 1) {
        error_at(L, start, here(L), "%s",
                 count == 0 ? "empty character literal"
                            : "character literal must contain exactly one character");
        bad = 1;
    }
    if (bad) {
        push(L, EC_TK_ERROR, start);
        return;
    }
    t = push(L, EC_TK_CHAR, start);
    if (t) t->v.cp = (uint32_t)cp;
}

/* ---- punctuation -------------------------------------------------------- */

static int lex_punct(Lx *L) {
    int c = peek(L, 0), c1 = peek(L, 1), c2 = peek(L, 2);
    int kind = EC_TK_ERROR, n = 1;

#define ONE(ch, k)   case ch: kind = k; break;
    switch (c) {
    ONE('(', EC_TK_LPAREN)
    ONE(')', EC_TK_RPAREN)
    ONE('{', EC_TK_LBRACE)
    ONE('}', EC_TK_RBRACE)
    ONE('[', EC_TK_LBRACKET)
    ONE(']', EC_TK_RBRACKET)
    ONE(';', EC_TK_SEMI)
    ONE(',', EC_TK_COMMA)
    ONE('.', EC_TK_DOT)
    ONE('~', EC_TK_TILDE)
    case ':':
        if (c1 == ':') kind = EC_TK_COLONCOLON, n = 2;
        else kind = EC_TK_COLON;
        break;
    case '?':
        if (c1 == '?') kind = EC_TK_QQ, n = 2;
        else if (c1 == '.') kind = EC_TK_QDOT, n = 2;
        else kind = EC_TK_QUESTION;
        break;
    case '+':
        if (c1 == '+') kind = EC_TK_PLUSPLUS, n = 2;
        else if (c1 == '=') kind = EC_TK_PLUS_ASSIGN, n = 2;
        else kind = EC_TK_PLUS;
        break;
    case '-':
        if (c1 == '-') kind = EC_TK_MINUSMINUS, n = 2;
        else if (c1 == '=') kind = EC_TK_MINUS_ASSIGN, n = 2;
        else if (c1 == '>') kind = EC_TK_ARROW, n = 2;
        else kind = EC_TK_MINUS;
        break;
    case '*':
        if (c1 == '=') kind = EC_TK_STAR_ASSIGN, n = 2;
        else kind = EC_TK_STAR;
        break;
    case '/':
        if (c1 == '=') kind = EC_TK_SLASH_ASSIGN, n = 2;
        else kind = EC_TK_SLASH;
        break;
    case '%':
        if (c1 == '=') kind = EC_TK_PERCENT_ASSIGN, n = 2;
        else kind = EC_TK_PERCENT;
        break;
    case '&':
        if (c1 == '&') kind = EC_TK_ANDAND, n = 2;
        else if (c1 == '=') kind = EC_TK_AMP_ASSIGN, n = 2;
        else kind = EC_TK_AMP;
        break;
    case '|':
        if (c1 == '|') kind = EC_TK_OROR, n = 2;
        else if (c1 == '=') kind = EC_TK_PIPE_ASSIGN, n = 2;
        else kind = EC_TK_PIPE;
        break;
    case '^':
        if (c1 == '=') kind = EC_TK_CARET_ASSIGN, n = 2;
        else kind = EC_TK_CARET;
        break;
    case '!':
        if (c1 == '=') kind = EC_TK_NE, n = 2;
        else kind = EC_TK_BANG;
        break;
    case '=':
        if (c1 == '=') kind = EC_TK_EQ, n = 2;
        else kind = EC_TK_ASSIGN;
        break;
    case '<':
        if (c1 == '<' && c2 == '=') kind = EC_TK_SHL_ASSIGN, n = 3;
        else if (c1 == '<') kind = EC_TK_SHL, n = 2;
        else if (c1 == '=') kind = EC_TK_LE, n = 2;
        else kind = EC_TK_LT;
        break;
    case '>':
        if (c1 == '>' && c2 == '=') kind = EC_TK_SHR_ASSIGN, n = 3;
        else if (c1 == '>') kind = EC_TK_SHR, n = 2;
        else if (c1 == '=') kind = EC_TK_GE, n = 2;
        else kind = EC_TK_GT;
        break;
    default:
        return 0;
    }
#undef ONE
    {
        Pos start = here(L);
        advance_n(L, (size_t)n);
        push(L, kind, start);
    }
    return 1;
}

/* ---- driver ------------------------------------------------------------- */

int ec_lex(ec_Alloc *A, ec_Arena *arena, ec_DiagList *diags, const char *file, const char *src,
           size_t len, ec_TokenArray *out) {
    Lx L;

    memset(out, 0, sizeof *out);
    out->A = A;

    memset(&L, 0, sizeof L);
    L.src = src ? src : "";
    L.len = src ? len : 0;
    L.line = 1;
    L.col = 1;
    L.line_start = 1;
    L.diags = diags;
    L.file = file;
    L.arena = arena;
    L.out = out;

    validate_utf8(&L);

    /* UTF-8 byte order mark */
    if (L.len >= 3 && memcmp(L.src, "\xEF\xBB\xBF", 3) == 0) L.pos = 3;

    while (!L.oom) {
        Pos start;
        int c;
        skip_trivia(&L);
        if (L.pos >= L.len) break;
        start = here(&L);
        c = peek(&L, 0);
        if (is_alpha(c)) lex_ident(&L, start);
        else if (is_digit(c)) lex_number(&L, start);
        else if (c == '"') lex_string(&L, start);
        else if (c == '\'') lex_char(&L, start);
        else if (!lex_punct(&L)) {
            uint32_t cp;
            int n = ec_utf8_decode((const unsigned char *)L.src + L.pos, L.len - L.pos, &cp);
            if (n == 0) { /* invalid UTF-8: reported by the pre-pass */
                advance(&L);
                while (L.pos < L.len && ec_utf8_is_cont((unsigned char)L.src[L.pos])) advance(&L);
            } else {
                char tmp[16];
                advance_n(&L, (size_t)n);
                if (cp >= 0x21 && cp < 0x7F) {
                    tmp[0] = '\'';
                    tmp[1] = (char)cp;
                    tmp[2] = '\'';
                    tmp[3] = '\0';
                } else {
                    static const char hex[] = "0123456789ABCDEF";
                    int i, w = cp > 0xFFFF ? 6 : 4;
                    tmp[0] = 'U';
                    tmp[1] = '+';
                    for (i = 0; i < w; i++) tmp[2 + i] = hex[(cp >> (4 * (w - 1 - i))) & 0xF];
                    tmp[2 + w] = '\0';
                }
                error_at(&L, start, here(&L), "unexpected character %s", tmp);
            }
            push(&L, EC_TK_ERROR, start);
        }
    }

    if (!L.oom) push(&L, EC_TK_EOF, here(&L));
    ec_mem_free(A, L.buf, L.buf_cap);
    if (L.oom) {
        ec_tokens_free(out);
        return -1;
    }
    return 0;
}

void ec_tokens_free(ec_TokenArray *t) {
    if (t->A) ec_mem_free(t->A, t->items, t->cap * sizeof *t->items);
    t->items = NULL;
    t->count = t->cap = 0;
}
