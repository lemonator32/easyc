/*
 * parse_util.c - token access, error reporting and node helpers.
 */
#include "front/parse_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ---- tokens ------------------------------------------------------------- */

/* Once memory runs out the parser sees only EOF, so it unwinds quickly. */
ec_Token *p_tok(Parser *P) {
    return &P->toks[P->oom ? P->ntoks - 1 : P->pos];
}

int p_kind(Parser *P, size_t ahead) {
    size_t i = P->pos + ahead;
    if (P->oom || i >= P->ntoks) i = P->ntoks - 1; /* the EOF token */
    return P->toks[i].kind;
}

int p_at(Parser *P, int kind) {
    return p_tok(P)->kind == kind;
}

ec_Token *p_next(Parser *P) {
    ec_Token *t = p_tok(P);
    if (t->kind != EC_TK_EOF) P->pos++;
    return t;
}

int p_accept(Parser *P, int kind) {
    if (!p_at(P, kind)) return 0;
    p_next(P);
    return 1;
}

ec_Token *p_expect(Parser *P, int kind, const char *context) {
    char what[96];
    const ec_Token *cur;
    if (p_at(P, kind)) return p_next(P);
    if (context) snprintf(what, sizeof what, "%s %s", ec_token_desc(kind), context);
    else snprintf(what, sizeof what, "%s", ec_token_desc(kind));

    /* A ';' missing at the end of a line is reported there, not at the
     * first token of the next line. */
    cur = p_tok(P);
    if (kind == EC_TK_SEMI && P->pos > 0 && cur->kind != EC_TK_ERROR &&
        cur->kind != EC_TK_EOF /* keep end-of-input errors "incomplete" */ && !P->oom &&
        P->toks[P->pos - 1].span.end_line < cur->span.line) {
        const ec_Token *prev = &P->toks[P->pos - 1];
        ec_Token at;
        memset(&at, 0, sizeof at);
        at.kind = EC_TK_SEMI;
        at.span.line = prev->span.end_line;
        at.span.col = prev->span.end_col;
        p_error_at(P, &at, "expected %s", what);
        return NULL;
    }
    p_error_unexpected(P, what);
    return NULL;
}

/* Rewrite the current token in place to drop its first character. */
static void split_first(ec_Token *t, int new_kind) {
    t->kind = (uint16_t)new_kind;
    t->off++;
    t->len--;
    t->span.col++;
    t->flags = 0;
}

int p_expect_gt(Parser *P) {
    ec_Token *t = p_tok(P);
    switch (t->kind) {
    case EC_TK_GT: p_next(P); return 1;
    case EC_TK_SHR: split_first(t, EC_TK_GT); return 1;
    case EC_TK_GE: split_first(t, EC_TK_ASSIGN); return 1;
    case EC_TK_SHR_ASSIGN: split_first(t, EC_TK_GE); return 1;
    default: p_error_unexpected(P, "'>' to close the generic argument list"); return 0;
    }
}

/* ---- diagnostics -------------------------------------------------------- */

static void report(Parser *P, const ec_Span *s, const char *fmt, va_list ap) {
    if (P->panic) return;
    P->panic = 1;
    if (ec_diag_addv(P->diags, EC_SEV_ERROR, P->file, s->line, s->col, s->end_line, s->end_col,
                     fmt, ap) != 0)
        P->oom = 1;
}

void p_error_at(Parser *P, const ec_Token *t, const char *fmt, ...) {
    va_list ap;
    if (t->kind == EC_TK_ERROR) { /* the lexer already reported it */
        P->panic = 1;
        return;
    }
    if (t->kind == EC_TK_EOF) {
        /* One error at end of input is enough; every enclosing construct
         * would otherwise report its own missing '}'. */
        if (P->incomplete) {
            P->panic = 1;
            return;
        }
        P->incomplete = 1;
    }
    va_start(ap, fmt);
    report(P, &t->span, fmt, ap);
    va_end(ap);
}

void p_error_node(Parser *P, const ec_Node *n, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    report(P, &n->span, fmt, ap);
    va_end(ap);
}

void p_error_unexpected(Parser *P, const char *expected) {
    ec_Token *t = p_tok(P);
    if (t->kind == EC_TK_IDENT || t->kind == EC_TK_MACRO) {
        p_error_at(P, t, "expected %s, found '%.*s'", expected, (int)t->len, P->src + t->off);
    } else {
        p_error_at(P, t, "expected %s, found %s", expected, ec_token_desc(t->kind));
    }
}

/* ---- nesting ------------------------------------------------------------ */

int p_enter(Parser *P) {
    if (P->depth >= EC_MAX_NESTING) {
        p_error_at(P, p_tok(P), "nesting is too deep (limit %d)", EC_MAX_NESTING);
        return 0;
    }
    P->depth++;
    return 1;
}

void p_leave(Parser *P) {
    P->depth--;
}

/* ---- nodes -------------------------------------------------------------- */

ec_Node *p_node(Parser *P, int kind, size_t start_tok) {
    ec_Node *n = ec_node_new(P->arena, kind);
    const ec_Token *t;
    if (!n) {
        P->oom = 1;
        memset(&P->oom_node, 0, sizeof P->oom_node);
        P->oom_node.kind = (uint16_t)kind;
        return &P->oom_node;
    }
    if (start_tok >= P->ntoks) start_tok = P->ntoks - 1;
    t = &P->toks[start_tok];
    n->span.line = t->span.line;
    n->span.col = t->span.col;
    n->span.end_line = t->span.end_line;
    n->span.end_col = t->span.end_col;
    return n;
}

void p_finish(Parser *P, ec_Node *n) {
    const ec_Token *last;
    if (P->pos == 0) return;
    last = &P->toks[P->pos - 1];
    /* Only extend: an empty production must not move the end before the start. */
    if (last->span.end_line > n->span.end_line ||
        (last->span.end_line == n->span.end_line && last->span.end_col > n->span.end_col)) {
        n->span.end_line = last->span.end_line;
        n->span.end_col = last->span.end_col;
    }
}

ec_Name p_name(Parser *P, const ec_Token *t) {
    ec_Name nm;
    size_t len = t->len;
    if (t->kind == EC_TK_MACRO && len) len--; /* drop the '!' */
    nm.s = ec_arena_strndup(P->arena, P->src + t->off, len);
    nm.n = (uint32_t)len;
    if (!nm.s) {
        P->oom = 1;
        nm.s = "";
        nm.n = 0;
    }
    return nm;
}

size_t p_mark(Parser *P) {
    return P->scratch_len;
}

void p_push(Parser *P, ec_Node *n) {
    if (P->scratch_len == P->scratch_cap) {
        size_t ncap = P->scratch_cap ? P->scratch_cap * 2 : 64;
        ec_Node **s = (ec_Node **)ec_mem_realloc_array(P->A, P->scratch, P->scratch_cap, ncap,
                                                       sizeof *s);
        if (!s) {
            P->oom = 1;
            return;
        }
        P->scratch = s;
        P->scratch_cap = ncap;
    }
    P->scratch[P->scratch_len++] = n;
}

ec_NodeList p_list(Parser *P, size_t mark) {
    ec_NodeList l;
    size_t n = P->scratch_len - mark;
    l.items = NULL;
    l.count = 0;
    if (n) {
        l.items = (ec_Node **)ec_arena_alloc(P->arena, n * sizeof *l.items);
        if (!l.items) {
            P->oom = 1;
        } else {
            memcpy(l.items, P->scratch + mark, n * sizeof *l.items);
            l.count = (uint32_t)n;
        }
    }
    P->scratch_len = mark;
    return l;
}
