#include "front/lexer.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static const char *const tok_spellings[TK__COUNT] = {
#define X(name, s) s,
    EC_TOKENS(X)
#undef X
};

const char *ec_tok_spelling(ec_TokKind k) {
    return (k >= 0 && k < TK__COUNT) ? tok_spellings[k] : "?";
}

void ec_lex_init(ec_Lexer *L, const char *file, const char *src, size_t len, ec_DiagList *d) {
    L->src = src;
    L->len = len;
    L->pos = 0;
    L->cur.line = 1;
    L->cur.col = 1;
    L->file = file;
    L->diags = d;
    /* Skip a UTF-8 byte order mark. */
    if (len >= 3 && (unsigned char)src[0] == 0xEF && (unsigned char)src[1] == 0xBB &&
        (unsigned char)src[2] == 0xBF) {
        L->pos = 3;
    }
}

void ec_lex_error(ec_DiagList *d, const char *file, ec_Span sp, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    ec_diag_addv(d, EC_SEV_ERROR, file, sp.start.line, sp.start.col, sp.end.line, sp.end.col, fmt,
                 ap);
    va_end(ap);
}

/* ---- UTF-8 ---------------------------------------------------------------- */

size_t ec_utf8_encode(uint32_t cp, char out[4]) {
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

size_t ec_utf8_decode(const unsigned char *s, size_t n, uint32_t *cp) {
    uint32_t c;
    size_t need, i;
    if (n == 0) {
        *cp = 0xFFFD;
        return 1;
    }
    c = s[0];
    if (c < 0x80) {
        *cp = c;
        return 1;
    } else if ((c & 0xE0) == 0xC0) {
        need = 1;
        c &= 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
        need = 2;
        c &= 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
        need = 3;
        c &= 0x07;
    } else {
        *cp = 0xFFFD;
        return 1;
    }
    if (need >= n) {
        *cp = 0xFFFD;
        return 1;
    }
    for (i = 1; i <= need; i++) {
        if ((s[i] & 0xC0) != 0x80) {
            *cp = 0xFFFD;
            return 1;
        }
        c = (c << 6) | (s[i] & 0x3F);
    }
    /* Reject overlong forms, surrogates and out-of-range values. */
    if ((need == 1 && c < 0x80) || (need == 2 && c < 0x800) || (need == 3 && c < 0x10000) ||
        c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) {
        *cp = 0xFFFD;
        return 1;
    }
    *cp = c;
    return need + 1;
}

/* ---- scanning --------------------------------------------------------------- */

static int peek(const ec_Lexer *L, size_t ahead) {
    size_t p = L->pos + ahead;
    return p < L->len ? (unsigned char)L->src[p] : -1;
}

static void advance(ec_Lexer *L) {
    unsigned char c;
    if (L->pos >= L->len) return;
    c = (unsigned char)L->src[L->pos++];
    if (c == '\n') {
        L->cur.line++;
        L->cur.col = 1;
    } else if ((c & 0xC0) != 0x80) {
        L->cur.col++;
    }
}

static int is_ident_start(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_digit(int c) {
    return c >= '0' && c <= '9';
}

static int is_ident_char(int c) {
    return is_ident_start(c) || is_digit(c);
}

/* Skips whitespace and comments. Returns nonzero if anything was skipped. */
static int skip_space(ec_Lexer *L) {
    int skipped = 0;
    for (;;) {
        int c = peek(L, 0);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v') {
            advance(L);
        } else if (c == '/' && peek(L, 1) == '/') {
            while (L->pos < L->len && peek(L, 0) != '\n') advance(L);
        } else if (c == '/' && peek(L, 1) == '*') {
            ec_Span sp;
            sp.start = L->cur;
            advance(L);
            advance(L);
            for (;;) {
                if (L->pos >= L->len) {
                    sp.end = L->cur;
                    sp.end.line = sp.start.line;
                    sp.end.col = sp.start.col + 2;
                    ec_lex_error(L->diags, L->file, sp, "unterminated block comment");
                    return 1;
                }
                if (peek(L, 0) == '*' && peek(L, 1) == '/') {
                    advance(L);
                    advance(L);
                    break;
                }
                advance(L);
            }
        } else {
            return skipped;
        }
        skipped = 1;
    }
}

static ec_TokKind keyword(const char *s, size_t n) {
    int k;
    for (k = TK_FIRST_KEYWORD; k < TK__COUNT; k++) {
        const char *kw = tok_spellings[k];
        if (strlen(kw) == n && memcmp(kw, s, n) == 0) return (ec_TokKind)k;
    }
    return TK_IDENT;
}

static ec_Token finish(ec_Lexer *L, ec_Token t, ec_TokKind k) {
    t.kind = k;
    t.len = (size_t)(L->src + L->pos - t.text);
    t.span.end = L->cur;
    return t;
}

/* Scan a quoted literal body; returns 0 if terminated. */
static int scan_quoted(ec_Lexer *L, int quote) {
    advance(L); /* opening quote */
    for (;;) {
        int c = peek(L, 0);
        if (c < 0 || c == '\n') return -1;
        if (c == quote) {
            advance(L);
            return 0;
        }
        if (c == '\\') {
            advance(L);
            if (peek(L, 0) < 0 || peek(L, 0) == '\n') return -1;
        }
        advance(L);
    }
}

ec_Token ec_lex_next(ec_Lexer *L) {
    ec_Token t;
    int c;

    t.space_before = skip_space(L);
    t.text = L->src + L->pos;
    t.span.start = L->cur;
    t.len = 0;

    c = peek(L, 0);
    if (c < 0) return finish(L, t, TK_EOF);

    if (is_ident_start(c)) {
        while (is_ident_char(peek(L, 0))) advance(L);
        t = finish(L, t, TK_IDENT);
        t.kind = keyword(t.text, t.len);
        return t;
    }

    if (is_digit(c) || (c == '.' && is_digit(peek(L, 1)))) {
        int is_float = 0;
        if (c == '0' && (peek(L, 1) == 'x' || peek(L, 1) == 'X' || peek(L, 1) == 'b' ||
                         peek(L, 1) == 'B' || peek(L, 1) == 'o' || peek(L, 1) == 'O')) {
            advance(L);
            advance(L);
            while (is_ident_char(peek(L, 0))) advance(L);
            return finish(L, t, TK_INT);
        }
        while (is_digit(peek(L, 0)) || peek(L, 0) == '_') advance(L);
        if (peek(L, 0) == '.' && peek(L, 1) != '.') {
            is_float = 1;
            advance(L);
            while (is_digit(peek(L, 0)) || peek(L, 0) == '_') advance(L);
        }
        if (peek(L, 0) == 'e' || peek(L, 0) == 'E') {
            int n = peek(L, 1);
            if (is_digit(n) || ((n == '+' || n == '-') && is_digit(peek(L, 2)))) {
                is_float = 1;
                advance(L);
                if (n == '+' || n == '-') advance(L);
                while (is_digit(peek(L, 0))) advance(L);
            }
        }
        /* Swallow any suffix so the decoder can report it as one token. */
        while (is_ident_char(peek(L, 0))) advance(L);
        return finish(L, t, is_float ? TK_FLOAT : TK_INT);
    }

    if (c == '"' || c == '\'') {
        if (scan_quoted(L, c) != 0) {
            t = finish(L, t, TK_ERROR);
            ec_lex_error(L->diags, L->file, t.span, c == '"' ? "unterminated string literal"
                                                             : "unterminated character literal");
            return t;
        }
        return finish(L, t, c == '"' ? TK_STRING : TK_CHAR);
    }

    advance(L);
#define TWO(ch, k2, k1) \
    if (peek(L, 0) == (ch)) { advance(L); return finish(L, t, k2); } return finish(L, t, k1)

    switch (c) {
    case '{': return finish(L, t, TK_LBRACE);
    case '}': return finish(L, t, TK_RBRACE);
    case '(': return finish(L, t, TK_LPAREN);
    case ')': return finish(L, t, TK_RPAREN);
    case '[': return finish(L, t, TK_LBRACKET);
    case ']': return finish(L, t, TK_RBRACKET);
    case ';': return finish(L, t, TK_SEMI);
    case ',': return finish(L, t, TK_COMMA);
    case ':': return finish(L, t, TK_COLON);
    case '?': return finish(L, t, TK_QUESTION);
    case '~': return finish(L, t, TK_TILDE);
    case '.':
        if (peek(L, 0) == '.') {
            advance(L);
            if (peek(L, 0) == '.') {
                advance(L);
                return finish(L, t, TK_ELLIPSIS);
            }
            return finish(L, t, TK_DOTDOT);
        }
        if (peek(L, 0) == ':') { advance(L); return finish(L, t, TK_DOT_COLON); }
        return finish(L, t, TK_DOT);
    case '+':
        if (peek(L, 0) == '+') { advance(L); return finish(L, t, TK_INC); }
        TWO('=', TK_PLUS_ASSIGN, TK_PLUS);
    case '-':
        if (peek(L, 0) == '-') { advance(L); return finish(L, t, TK_DEC); }
        if (peek(L, 0) == '>') {
            advance(L);
            if (peek(L, 0) == ':') { advance(L); return finish(L, t, TK_ARROW_COLON); }
            return finish(L, t, TK_ARROW);
        }
        TWO('=', TK_MINUS_ASSIGN, TK_MINUS);
    case '*': TWO('=', TK_STAR_ASSIGN, TK_STAR);
    case '/': TWO('=', TK_SLASH_ASSIGN, TK_SLASH);
    case '%': TWO('=', TK_PERCENT_ASSIGN, TK_PERCENT);
    case '^': TWO('=', TK_CARET_ASSIGN, TK_CARET);
    case '=': TWO('=', TK_EQ, TK_ASSIGN);
    case '!': TWO('=', TK_NE, TK_BANG);
    case '&':
        if (peek(L, 0) == '&') { advance(L); return finish(L, t, TK_ANDAND); }
        TWO('=', TK_AMP_ASSIGN, TK_AMP);
    case '|':
        if (peek(L, 0) == '|') { advance(L); return finish(L, t, TK_OROR); }
        TWO('=', TK_PIPE_ASSIGN, TK_PIPE);
    case '<':
        if (peek(L, 0) == '<') {
            advance(L);
            TWO('=', TK_SHL_ASSIGN, TK_SHL);
        }
        TWO('=', TK_LE, TK_LT);
    case '>':
        if (peek(L, 0) == '>') {
            advance(L);
            TWO('=', TK_SHR_ASSIGN, TK_SHR);
        }
        TWO('=', TK_GE, TK_GT);
    case '#': {
        size_t save = L->pos;
        while (peek(L, 0) == ' ') advance(L);
        if (L->len - L->pos >= 7 && memcmp(L->src + L->pos, "include", 7) == 0) {
            while (L->pos < L->len && peek(L, 0) != '\n') advance(L);
            t = finish(L, t, TK_ERROR);
            ec_lex_error(L->diags, L->file, t.span,
                         "EasyC has no preprocessor; use 'import \"file\";' instead of #include");
            return t;
        }
        (void)save;
        while (L->pos < L->len && peek(L, 0) != '\n') advance(L);
        t = finish(L, t, TK_ERROR);
        ec_lex_error(L->diags, L->file, t.span,
                     "EasyC has no preprocessor ('#' is not a valid token)");
        return t;
    }
    default:
        break;
    }
#undef TWO

    /* Consume the rest of a multi-byte character so it is reported once. */
    while (L->pos < L->len && ((unsigned char)L->src[L->pos] & 0xC0) == 0x80) advance(L);
    t = finish(L, t, TK_ERROR);
    if (c >= 0x20 && c < 0x7F) {
        ec_lex_error(L->diags, L->file, t.span, "unexpected character '%c'", c);
    } else {
        ec_lex_error(L->diags, L->file, t.span, "unexpected character in source");
    }
    return t;
}

/* ---- literal decoding --------------------------------------------------------- */

int ec_lex_int_value(ec_DiagList *d, const char *file, const ec_Token *t, uint64_t *out) {
    const char *s = t->text, *end = t->text + t->len;
    unsigned base = 10;
    uint64_t v = 0;
    int ndigits = 0, last_us = 0;

    if (t->len > 1 && s[0] == '0') {
        switch (s[1]) {
        case 'x': case 'X': base = 16; s += 2; break;
        case 'b': case 'B': base = 2; s += 2; break;
        case 'o': case 'O': base = 8; s += 2; break;
        default:
            if (is_digit(s[1]) || s[1] == '_') {
                ec_lex_error(d, file, t->span,
                             "leading zeros are not allowed in integer literals (EasyC has no "
                             "C-style octal; write 0o%.*s for octal)",
                             (int)(t->len - 1), t->text + 1);
                return -1;
            }
        }
    }
    for (; s < end; s++) {
        unsigned dv;
        char c = *s;
        if (c == '_' && ndigits > 0) {
            last_us = 1;
            continue;
        }
        if (c >= '0' && c <= '9') dv = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') dv = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') dv = (unsigned)(c - 'A' + 10);
        else dv = 99;
        if (dv >= base) {
            if (base == 10 && ndigits > 0 &&
                (c == 'u' || c == 'U' || c == 'l' || c == 'L' || c == 'f' || c == 'F')) {
                ec_lex_error(d, file, t->span,
                             "integer literal suffixes are not supported; use a cast such as "
                             "(long)%.*s",
                             (int)(s - t->text), t->text);
            } else {
                ec_lex_error(d, file, t->span, "invalid digit '%c' in integer literal", c);
            }
            return -1;
        }
        last_us = 0;
        ndigits++;
        if (v > (UINT64_MAX - dv) / base) {
            ec_lex_error(d, file, t->span, "integer literal is too large");
            return -1;
        }
        v = v * base + dv;
    }
    if (ndigits == 0 || last_us) {
        ec_lex_error(d, file, t->span, "malformed integer literal");
        return -1;
    }
    *out = v;
    return 0;
}

int ec_lex_float_value(ec_DiagList *d, const char *file, const ec_Token *t, double *out) {
    char buf[128];
    size_t i, n = 0;
    char *endp;

    for (i = 0; i < t->len; i++) {
        char c = t->text[i];
        if (c == '_') continue;
        if (!(is_digit(c) || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-')) {
            ec_lex_error(d, file, t->span,
                         "invalid suffix on floating-point literal (EasyC has no 'f' suffix; "
                         "a literal converts to float where needed)");
            return -1;
        }
        if (n + 1 >= sizeof buf) {
            ec_lex_error(d, file, t->span, "floating-point literal is too long");
            return -1;
        }
        buf[n++] = c;
    }
    buf[n] = '\0';
    /* TODO(M5): locale-independent parser (plan 4.2). The library never calls
     * setlocale, so strtod sees the "C" locale unless the host changes it. */
    errno = 0;
    *out = strtod(buf, &endp);
    if (*endp != '\0') {
        ec_lex_error(d, file, t->span, "malformed floating-point literal");
        return -1;
    }
    if (errno == ERANGE && (*out > 1.0 || *out < -1.0)) {
        ec_lex_error(d, file, t->span, "floating-point literal is out of range");
        return -1;
    }
    return 0;
}

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Decode one (possibly escaped) element starting at *p. For \x escapes the
 * value is a raw byte (*is_byte = 1). */
static int decode_elem(ec_DiagList *d, const char *file, const ec_Token *t, const char **p,
                       const char *end, uint32_t *cp, int *is_byte) {
    const char *s = *p;
    *is_byte = 0;
    if (*s != '\\') {
        *p = s + ec_utf8_decode((const unsigned char *)s, (size_t)(end - s), cp);
        return 0;
    }
    s++;
    switch (*s) {
    case 'n': *cp = '\n'; break;
    case 't': *cp = '\t'; break;
    case 'r': *cp = '\r'; break;
    case '0': *cp = 0; break;
    case '\\': *cp = '\\'; break;
    case '"': *cp = '"'; break;
    case '\'': *cp = '\''; break;
    case 'x': {
        int h1 = s + 1 < end ? hexval(s[1]) : -1, h2 = s + 2 < end ? hexval(s[2]) : -1;
        if (h1 < 0 || h2 < 0) {
            ec_lex_error(d, file, t->span, "\\x escape needs exactly two hex digits");
            return -1;
        }
        *cp = (uint32_t)(h1 * 16 + h2);
        *is_byte = 1;
        s += 2;
        break;
    }
    case 'u': {
        uint32_t v = 0;
        int nd = 0;
        if (s + 1 >= end || s[1] != '{') {
            ec_lex_error(d, file, t->span, "\\u escape must be written \\u{XXXX}");
            return -1;
        }
        s += 2;
        while (s < end && *s != '}') {
            int h = hexval(*s);
            if (h < 0 || nd >= 6) {
                ec_lex_error(d, file, t->span, "invalid \\u{...} escape");
                return -1;
            }
            v = v * 16 + (uint32_t)h;
            nd++;
            s++;
        }
        if (s >= end || nd == 0 || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) {
            ec_lex_error(d, file, t->span, "invalid \\u{...} escape (not a Unicode scalar value)");
            return -1;
        }
        *cp = v;
        break;
    }
    default:
        ec_lex_error(d, file, t->span, "unknown escape sequence '\\%c'", *s);
        return -1;
    }
    *p = s + 1;
    return 0;
}

int ec_lex_char_value(ec_DiagList *d, const char *file, const ec_Token *t, uint32_t *out) {
    const char *p = t->text + 1, *end = t->text + t->len - 1;
    int is_byte;
    if (p >= end) {
        ec_lex_error(d, file, t->span, "empty character literal");
        return -1;
    }
    if (decode_elem(d, file, t, &p, end, out, &is_byte) != 0) return -1;
    if (p != end) {
        ec_lex_error(d, file, t->span,
                     "character literal holds more than one character (use \"...\" for strings)");
        return -1;
    }
    return 0;
}

int ec_lex_string_value(ec_DiagList *d, const char *file, const ec_Token *t, char *buf,
                        size_t *out_len) {
    const char *p = t->text + 1, *end = t->text + t->len - 1;
    size_t n = 0;
    while (p < end) {
        uint32_t cp;
        int is_byte;
        if (*p != '\\') { /* copy raw bytes verbatim */
            buf[n++] = *p++;
            continue;
        }
        if (decode_elem(d, file, t, &p, end, &cp, &is_byte) != 0) return -1;
        if (is_byte) buf[n++] = (char)cp;
        else n += ec_utf8_encode(cp, buf + n);
    }
    *out_len = n;
    return 0;
}
