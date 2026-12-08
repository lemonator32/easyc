/*
 * parser.c - recursive-descent parser.
 *
 * Type names must be known while parsing (spec 3.2: `a * b;` is a declaration
 * only if `a` names a type), so a pre-pass collects every struct, enum and
 * typedef name in the file first; top-level names are order-independent.
 *
 * Error handling: the first error in a statement or declaration is reported,
 * then the parser skips ahead to a likely boundary (`;` or `}`) and resumes.
 */
#include "front/parser.h"

#include "core/ptrmap.h"
#include "core/vec.h"
#include "front/lexer.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define MAX_DEPTH 200
#define MAX_ERRORS 100

typedef struct Parser {
    ec_Lexer     lex;
    ec_Token     tok, next, prev;
    ec_Arena    *arena;
    ec_Alloc    *A;
    ec_Interns  *in;
    ec_DiagList *diags;
    const char  *file;
    ec_PtrMap    typenames;
    int          panic;
    int          depth;
    int          errors;
    int          vec_err;
    int          decls_only; /* EC_PARSE_DECLS_ONLY: no top-level statements */
} Parser;

/* ---- tokens and errors ---------------------------------------------------- */

static ec_Token lex_skip_errors(Parser *P) {
    ec_Token t = ec_lex_next(&P->lex);
    while (t.kind == TK_ERROR) {
        P->errors++;
        t = ec_lex_next(&P->lex);
    }
    return t;
}

static void advance(Parser *P) {
    P->prev = P->tok;
    P->tok = P->next;
    if (P->tok.kind != TK_EOF) P->next = lex_skip_errors(P);
}

static int at(const Parser *P, ec_TokKind k) {
    return P->tok.kind == k;
}

static int accept(Parser *P, ec_TokKind k) {
    if (P->tok.kind != k) return 0;
    advance(P);
    return 1;
}

static void verror(Parser *P, ec_Span sp, const char *fmt, va_list ap) {
    if (P->panic) return;
    P->panic = 1;
    P->errors++;
    if (P->errors > MAX_ERRORS) return;
    ec_diag_addv(P->diags, EC_SEV_ERROR, P->file, sp.start.line, sp.start.col, sp.end.line,
                 sp.end.col, fmt, ap);
}

static void error_at(Parser *P, ec_Span sp, const char *fmt, ...) EC_PRINTF_LIKE(3, 4);
static void error_at(Parser *P, ec_Span sp, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    verror(P, sp, fmt, ap);
    va_end(ap);
}

/* An error that leaves the parse in sync (e.g. an unknown attribute): report
 * it without entering panic mode, so later errors are still reported. */
static void error_recover(Parser *P, ec_Span sp, const char *fmt, ...) EC_PRINTF_LIKE(3, 4);
static void error_recover(Parser *P, ec_Span sp, const char *fmt, ...) {
    va_list ap;
    int was = P->panic;
    va_start(ap, fmt);
    verror(P, sp, fmt, ap);
    va_end(ap);
    P->panic = was;
}

static void error_here(Parser *P, const char *fmt, ...) EC_PRINTF_LIKE(2, 3);
static void error_here(Parser *P, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    verror(P, P->tok.span, fmt, ap);
    va_end(ap);
}

/* A short description of the current token for "found ..." messages. */
static void describe(const ec_Token *t, char *buf, size_t n) {
    switch (t->kind) {
    case TK_EOF: snprintf(buf, n, "end of file"); break;
    case TK_IDENT: snprintf(buf, n, "'%.*s'", (int)(t->len > 40 ? 40 : t->len), t->text); break;
    case TK_INT: case TK_FLOAT: case TK_CHAR: case TK_STRING:
        snprintf(buf, n, "%s %.*s", ec_tok_spelling(t->kind), (int)(t->len > 40 ? 40 : t->len),
                 t->text);
        break;
    default: snprintf(buf, n, "'%s'", ec_tok_spelling(t->kind)); break;
    }
}

/* Point at the end of the previous token: "expected ';'" belongs there, not
 * at the start of the next line. */
static ec_Span after_prev(const Parser *P) {
    ec_Span sp;
    sp.start = P->prev.span.end;
    sp.end = sp.start;
    sp.end.col++;
    return sp;
}

static int expect(Parser *P, ec_TokKind k, const char *context) {
    char found[64];
    if (accept(P, k)) return 1;
    describe(&P->tok, found, sizeof found);
    if (k == TK_SEMI || k == TK_RPAREN || k == TK_RBRACKET) {
        error_at(P, after_prev(P), "expected '%s' %s", ec_tok_spelling(k), context);
    } else {
        error_here(P, "expected '%s' %s, found %s", ec_tok_spelling(k), context, found);
    }
    return 0;
}

/* Can this token begin a statement? Used to resume after an error. */
static int starts_stmt(const Parser *P, const ec_Token *t);

/* Skip to the end of the current statement. Stops after `;` or before `}`
 * at brace depth 0, or at a token that starts a statement on a new line
 * (the usual shape of a missing `;`). `start` is where the failed statement
 * began; recovery always moves past it so the parser makes progress. */
static void sync_stmt(Parser *P, const char *start) {
    int depth = 0;
    while (!at(P, TK_EOF)) {
        if (depth == 0 && at(P, TK_SEMI)) {
            advance(P);
            break;
        }
        if (depth == 0 && at(P, TK_RBRACE)) break;
        if (depth == 0 && P->tok.text != start &&
            P->tok.span.start.line > P->prev.span.end.line && starts_stmt(P, &P->tok))
            break;
        if (at(P, TK_LBRACE)) depth++;
        if (at(P, TK_RBRACE) && depth > 0) depth--;
        advance(P);
    }
    P->panic = 0;
}

/* Skip to the start of the next top-level declaration. */
static void sync_top(Parser *P) {
    int depth = 0;
    while (!at(P, TK_EOF)) {
        if (at(P, TK_LBRACE)) depth++;
        if (at(P, TK_RBRACE)) {
            if (depth > 0) depth--;
            if (depth == 0) {
                advance(P);
                accept(P, TK_SEMI);
                break;
            }
        }
        if (depth == 0 && at(P, TK_SEMI)) {
            advance(P);
            break;
        }
        advance(P);
    }
    P->panic = 0;
}

/* ---- allocation ------------------------------------------------------------- */

static void *alloc(Parser *P, size_t n) {
    return ec_arena_alloc(P->arena, n);
}

/* Move a temporary vector into the arena. */
static void *finish_vec(Parser *P, void *items, size_t count, size_t cap, size_t elem) {
    void *out = NULL;
    if (count) out = ec_arena_dup(P->arena, items, count * elem);
    ec_mem_free(P->A, items, cap * elem);
    if (P->vec_err) P->arena->oom = 1;
    return out;
}

static ec_Span span_from(const Parser *P, ec_Pos start) {
    ec_Span sp;
    sp.start = start;
    sp.end = P->prev.span.end;
    return sp;
}

static ec_Expr *new_expr(Parser *P, ec_ExprKind k, ec_Span sp) {
    ec_Expr *e = (ec_Expr *)alloc(P, sizeof *e);
    if (!e) return NULL;
    e->kind = k;
    e->span = sp;
    return e;
}

static ec_Stmt *new_stmt(Parser *P, ec_StmtKind k, ec_Span sp) {
    ec_Stmt *s = (ec_Stmt *)alloc(P, sizeof *s);
    if (!s) return NULL;
    s->kind = k;
    s->span = sp;
    return s;
}

static const char *intern_tok(Parser *P, const ec_Token *t) {
    return ec_intern(P->in, t->text, t->len);
}

/* ---- type names ------------------------------------------------------------- */

static int is_typename(const Parser *P, const ec_Token *t) {
    const char *name;
    if (t->kind != TK_IDENT) return 0;
    name = ec_intern(P->in, t->text, t->len);
    return name && ec_ptrmap_get(&P->typenames, name) != NULL;
}

static int is_builtin_type_kw(ec_TokKind k) {
    return k >= TK_FIRST_TYPE_KW && k <= TK_LAST_TYPE_KW;
}

static int starts_type(const Parser *P, const ec_Token *t) {
    return is_builtin_type_kw(t->kind) || t->kind == TK_KW_CONST || t->kind == TK_KW_AUTO ||
           t->kind == TK_KW_STRUCT || t->kind == TK_KW_ENUM || is_typename(P, t);
}

/* At `Type.member` (a struct member's default value, spec 3.8.1)? */
static int at_type_member(const Parser *P) {
    return P->tok.kind == TK_IDENT && P->next.kind == TK_DOT && is_typename(P, &P->tok);
}

static int starts_stmt(const Parser *P, const ec_Token *t) {
    switch (t->kind) {
    case TK_KW_IF: case TK_KW_WHILE: case TK_KW_DO: case TK_KW_FOR: case TK_KW_SWITCH:
    case TK_KW_RETURN: case TK_KW_BREAK: case TK_KW_CONTINUE: case TK_KW_CASE:
    case TK_KW_DEFAULT: case TK_IDENT: case TK_LBRACE: case TK_KW_DEFER: case TK_KW_TRY:
    case TK_KW_THROW: case TK_KW_GOTO:
        return 1;
    default:
        return starts_type(P, t);
    }
}

/* A lexical scan of the top level: collects struct, enum and typedef names
 * (into `all`, if given) and, for module loading (ec_prescan), the imports and
 * the exported type names. */
typedef struct ScanOut {
    EC_VEC(ec_ImportRef) imports;
    EC_VEC(const char *) types;
    int err;
} ScanOut;

static void scan_add(ec_Arena *arena, ec_Interns *in, ec_PtrMap *all, ScanOut *out,
                     const ec_Token *t, int exported) {
    const char *name = ec_intern(in, t->text, t->len);
    if (!name) {
        arena->oom = 1;
        return;
    }
    if (all && ec_ptrmap_put(all, name, (void *)name) != 0) arena->oom = 1;
    if (out && exported) EC_VEC_PUSH(arena->A, &out->types, name, &out->err);
}

static void scan_top(ec_Arena *arena, ec_Interns *in, const char *file, const char *src,
                     size_t len, ec_PtrMap *all, ScanOut *out, int all_exported) {
    ec_DiagList scratch;
    ec_Lexer L;
    ec_Token t;
    int depth = 0, exported = 0;

    ec_diag_init(&scratch, arena->A);
    ec_lex_init(&L, file, src, len, &scratch);
    t = ec_lex_next(&L);
    while (t.kind != TK_EOF) {
        int was_export = exported || all_exported;
        exported = 0;
        if (t.kind == TK_LBRACE) depth++;
        else if (t.kind == TK_RBRACE && depth > 0) depth--;
        if (depth == 0 && t.kind == TK_KW_EXPORT) {
            exported = 1;
            t = ec_lex_next(&L);
            continue;
        }
        if (depth == 0 && t.kind == TK_KW_IMPORT) {
            t = ec_lex_next(&L);
            if (t.kind == TK_STRING && out) {
                ec_ImportRef r;
                size_t n = 0;
                char *buf = (char *)ec_arena_alloc(arena, t.len + 1);
                if (!buf) return;
                if (ec_lex_string_value(&scratch, file, &t, buf, &n) == 0) {
                    buf[n] = '\0';
                    r.path = buf;
                    r.len = n;
                    r.span = t.span;
                    EC_VEC_PUSH(arena->A, &out->imports, r, &out->err);
                }
            }
            continue;
        }
        if (depth == 0 && (t.kind == TK_KW_STRUCT || t.kind == TK_KW_ENUM)) {
            t = ec_lex_next(&L);
            if (t.kind == TK_IDENT) scan_add(arena, in, all, out, &t, was_export);
            continue;
        }
        if (depth == 0 && t.kind == TK_KW_TYPEDEF) {
            ec_Token last;
            int paren = 0, found = 0;
            memset(&last, 0, sizeof last);
            last.kind = TK_EOF;
            t = ec_lex_next(&L);
            while (t.kind != TK_EOF && t.kind != TK_SEMI && t.kind != TK_LBRACE) {
                if (t.kind == TK_LPAREN) {
                    ec_Token n = ec_lex_next(&L);
                    paren++;
                    if (paren == 1 && n.kind == TK_STAR && !found) {
                        n = ec_lex_next(&L);
                        if (n.kind == TK_IDENT) {
                            last = n;
                            found = 1;
                        }
                    }
                    t = n;
                    continue;
                }
                if (t.kind == TK_RPAREN && paren > 0) paren--;
                if (t.kind == TK_IDENT && paren == 0 && !found) last = t;
                /* `typedef int Name[N];` - the name precedes the brackets */
                if (t.kind == TK_LBRACKET && last.kind == TK_IDENT) found = 1;
                t = ec_lex_next(&L);
            }
            if (last.kind == TK_IDENT) scan_add(arena, in, all, out, &last, was_export);
            continue;
        }
        t = ec_lex_next(&L);
    }
    ec_diag_free(&scratch);
}

int ec_prescan(ec_Arena *arena, ec_Interns *interns, const char *file, const char *src,
               size_t len, int all_exported, ec_Prescan *out) {
    ScanOut so;
    memset(&so, 0, sizeof so);
    memset(out, 0, sizeof *out);
    scan_top(arena, interns, file, src, len, NULL, &so, all_exported);
    if (so.err) arena->oom = 1;
    out->nimports = so.imports.count;
    if (so.imports.count)
        out->imports = (ec_ImportRef *)ec_arena_dup(arena, so.imports.items,
                                                    so.imports.count * sizeof *so.imports.items);
    out->ntypes = so.types.count;
    if (so.types.count)
        out->types = (const char **)ec_arena_dup(arena, (void *)so.types.items,
                                                 so.types.count * sizeof *so.types.items);
    EC_VEC_FREE(arena->A, &so.imports);
    EC_VEC_FREE(arena->A, &so.types);
    return arena->oom ? -1 : 0;
}

/* ---- types -------------------------------------------------------------------- */

static ec_Expr *parse_expr(Parser *P);
static ec_Expr *parse_assign(Parser *P);
static ec_Expr *parse_unary(Parser *P);
static ec_Stmt *parse_stmt(Parser *P);
static int reject_attrs(Parser *P);
static ec_Stmt *parse_block(Parser *P);
static int parse_init_list(Parser *P, ec_InitList *out);

/* Parses `[const] base [const] {*}`. For `struct X` / `enum X` usage the
 * keyword is accepted and ignored. */
static ec_TypeExpr *parse_type_base(Parser *P) {
    ec_TypeExpr *te = (ec_TypeExpr *)alloc(P, sizeof *te);
    ec_Pos start = P->tok.span.start;
    if (!te) return NULL;

    if (accept(P, TK_KW_CONST)) te->is_const = 1;
    if (at(P, TK_KW_STRUCT) || at(P, TK_KW_ENUM)) {
        advance(P);
        if (!at(P, TK_IDENT)) {
            error_here(P, "expected a struct or enum name");
            return NULL;
        }
    }
    if (is_builtin_type_kw(P->tok.kind) || at(P, TK_KW_AUTO)) {
        te->base = P->tok.kind;
        advance(P);
    } else if (at(P, TK_IDENT)) {
        te->base = TK_IDENT;
        te->name = intern_tok(P, &P->tok);
        if (!is_typename(P, &P->tok)) {
            error_here(P, "unknown type name '%.*s'", (int)P->tok.len, P->tok.text);
            return NULL;
        }
        advance(P);
    } else {
        char found[64];
        describe(&P->tok, found, sizeof found);
        error_here(P, "expected a type, found %s", found);
        return NULL;
    }
    if (accept(P, TK_KW_CONST)) te->is_const = 1;
    if (at(P, TK_STAR)) {
        te->ptr_span.start = P->tok.span.start;
        while (accept(P, TK_STAR)) {
            te->ptr_depth++;
            te->ptr_const = 0;
            if (accept(P, TK_KW_CONST)) { /* `int *const p` */
                if (at(P, TK_STAR)) {
                    error_here(P, "'const' between pointer levels is not supported; use a "
                                  "typedef for the inner pointer type");
                    return NULL;
                }
                te->ptr_const = 1;
            }
        }
        te->ptr_span.end = P->prev.span.end;
    }
    te->span = span_from(P, start);
    return te;
}

/* Array suffix after a declarator name: [N], [] or [..]. */
static int parse_array_suffix(Parser *P, ec_TypeExpr *te) {
    ec_Pos start;
    if (!at(P, TK_LBRACKET)) return 1;
    start = P->tok.span.start;
    advance(P);
    if (accept(P, TK_RBRACKET)) {
        te->array = ARR_SLICE;
    } else if (accept(P, TK_DOTDOT)) {
        te->array = ARR_DYN;
        if (!expect(P, TK_RBRACKET, "after '[..'")) return 0;
    } else if (at(P, TK_KW_CONST) ||
               (is_builtin_type_kw(P->tok.kind) && P->next.kind != TK_LPAREN) ||
               (at(P, TK_IDENT) && is_typename(P, &P->tok) && P->next.kind != TK_DOT &&
                P->next.kind != TK_LPAREN)) {
        /* `V name[K]`: a map. Type names are known before declarations are
         * parsed, so a type here cannot be a constant size. */
        te->array = ARR_MAP;
        te->map_key = parse_type_base(P);
        if (!te->map_key) return 0;
        if (!expect(P, TK_RBRACKET, "after the map's key type")) return 0;
    } else {
        te->array = ARR_FIXED;
        te->array_len = parse_expr(P);
        if (!te->array_len) return 0;
        if (!expect(P, TK_RBRACKET, "after array size")) return 0;
    }
    te->array_span = span_from(P, start);
    te->span.end = P->prev.span.end;
    if (at(P, TK_LBRACKET)) {
        error_here(P, te->array == ARR_MAP
                          ? "a map's values cannot be arrays or maps; wrap them in a struct"
                          : "arrays of arrays are not supported; use an array of structs");
        return 0;
    }
    return 1;
}

/* The function-pointer form `(*Name)(params)`, after the return type `te`
 * has been parsed. Marks `te` as the function pointer type (its fields
 * describe the return type) and stores the name. Parameter names are
 * optional and ignored. */
static int parse_funcptr_rest(Parser *P, ec_TypeExpr *te, const char **name,
                              ec_Span *name_span, const char *what) {
    EC_VEC(ec_TypeExpr *) ps = {NULL, 0, 0};
    advance(P); /* ( */
    if (!expect(P, TK_STAR, "in function pointer type")) return 0;
    if (!at(P, TK_IDENT)) {
        error_here(P, "expected the function pointer %s", what);
        return 0;
    }
    *name = intern_tok(P, &P->tok);
    *name_span = P->tok.span;
    advance(P);
    if (at(P, TK_LBRACKET)) {
        error_here(P, "arrays of function pointers need a typedef for the function pointer "
                      "type");
        return 0;
    }
    if (!expect(P, TK_RPAREN, "after the function pointer name")) return 0;
    if (!expect(P, TK_LPAREN, "to start the parameter types")) return 0;
    if (at(P, TK_KW_VOID) && P->next.kind == TK_RPAREN) advance(P);
    if (!at(P, TK_RPAREN)) {
        do {
            ec_TypeExpr *pt = parse_type_base(P);
            if (!pt) goto fail;
            if (at(P, TK_IDENT)) advance(P); /* optional parameter name */
            if (!parse_array_suffix(P, pt)) goto fail;
            EC_VEC_PUSH(P->A, &ps, pt, &P->vec_err);
        } while (accept(P, TK_COMMA));
    }
    if (!expect(P, TK_RPAREN, "to close the parameter types")) goto fail;
    te->nfparams = ps.count;
    te->fparams = (ec_TypeExpr **)finish_vec(P, (void *)ps.items, ps.count, ps.cap,
                                             sizeof *ps.items);
    te->is_funcptr = 1;
    return 1;
fail:
    EC_VEC_FREE(P->A, &ps);
    return 0;
}

/* A declarator: name plus optional array suffix. The base type is copied so
 * that `int a, b[3];` gives each name its own TypeExpr. With `allow_funcptr`
 * (struct members and function parameters), `R (*name)(params)` is also
 * accepted. */
static ec_TypeExpr *parse_declarator_ex(Parser *P, const ec_TypeExpr *base, const char **name,
                                        ec_Span *name_span, int allow_funcptr) {
    ec_TypeExpr *te;
    if (allow_funcptr && at(P, TK_LPAREN) && P->next.kind == TK_STAR) {
        te = (ec_TypeExpr *)ec_arena_dup(P->arena, base, sizeof *base);
        if (!te) return NULL;
        if (!parse_funcptr_rest(P, te, name, name_span, "name")) return NULL;
        return te;
    }
    if (!at(P, TK_IDENT)) {
        char found[64];
        describe(&P->tok, found, sizeof found);
        if (at(P, TK_LPAREN)) {
            error_here(P, "function pointer types must be declared with typedef here "
                          "(the inline form is allowed for struct members and parameters)");
        } else {
            error_here(P, "expected a name, found %s", found);
        }
        return NULL;
    }
    te = (ec_TypeExpr *)ec_arena_dup(P->arena, base, sizeof *base);
    if (!te) return NULL;
    *name = intern_tok(P, &P->tok);
    *name_span = P->tok.span;
    advance(P);
    if (!parse_array_suffix(P, te)) return NULL;
    return te;
}

static ec_TypeExpr *parse_declarator(Parser *P, const ec_TypeExpr *base, const char **name,
                                     ec_Span *name_span) {
    return parse_declarator_ex(P, base, name, name_span, 0);
}

/* ---- expressions ---------------------------------------------------------------- */

static int binary_prec(ec_TokKind k) {
    switch (k) {
    case TK_OROR: return 1;
    case TK_ANDAND: return 2;
    case TK_PIPE: return 3;
    case TK_CARET: return 4;
    case TK_AMP: return 5;
    case TK_EQ: case TK_NE: return 6;
    case TK_LT: case TK_GT: case TK_LE: case TK_GE: return 7;
    case TK_SHL: case TK_SHR: return 8;
    case TK_PLUS: case TK_MINUS: return 9;
    case TK_STAR: case TK_SLASH: case TK_PERCENT: return 10;
    default: return 0;
    }
}

static int is_assign_op(ec_TokKind k) {
    switch (k) {
    case TK_ASSIGN: case TK_PLUS_ASSIGN: case TK_MINUS_ASSIGN: case TK_STAR_ASSIGN:
    case TK_SLASH_ASSIGN: case TK_PERCENT_ASSIGN: case TK_AMP_ASSIGN: case TK_PIPE_ASSIGN:
    case TK_CARET_ASSIGN: case TK_SHL_ASSIGN: case TK_SHR_ASSIGN:
        return 1;
    default:
        return 0;
    }
}

static ec_Expr *parse_string(Parser *P) {
    ec_Pos start = P->tok.span.start;
    size_t total = 0, n = 0;
    char *buf;
    ec_Expr *e;
    int bad = 0;

    /* Adjacent literals concatenate, as in C. Sum the raw lengths first. */
    {
        ec_Token toks[64];
        size_t nt = 0, i;
        while (at(P, TK_STRING)) {
            if (nt == 64) {
                error_here(P, "too many adjacent string literals");
                return NULL;
            }
            toks[nt++] = P->tok;
            total += P->tok.len;
            advance(P);
        }
        buf = (char *)alloc(P, total + 1);
        if (!buf) return NULL;
        for (i = 0; i < nt; i++) {
            size_t k = 0;
            if (ec_lex_string_value(P->diags, P->file, &toks[i], buf + n, &k) != 0) {
                bad = 1;
                P->errors++;
            }
            n += k;
        }
    }
    if (bad) {
        P->panic = 1;
        return NULL;
    }
    e = new_expr(P, E_STRING, span_from(P, start));
    if (!e) return NULL;
    e->u.slit.s = buf;
    e->u.slit.len = n;
    return e;
}

static ec_Expr *parse_compound(Parser *P, ec_TypeExpr *te, ec_Pos start) {
    ec_Expr *e = new_expr(P, E_COMPOUND, te->span);
    if (!e) return NULL;
    e->u.compound.te = te;
    if (!parse_init_list(P, &e->u.compound.init)) return NULL;
    e->span = span_from(P, start);
    return e;
}

static ec_Expr *parse_primary(Parser *P) {
    ec_Token t = P->tok;
    ec_Expr *e;
    char found[64];

    switch (t.kind) {
    case TK_INT: {
        uint64_t v;
        advance(P);
        if (ec_lex_int_value(P->diags, P->file, &t, &v) != 0) {
            P->errors++;
            v = 0;
        }
        e = new_expr(P, E_INT, t.span);
        if (e) e->u.ilit.value = v;
        return e;
    }
    case TK_FLOAT: {
        double v;
        advance(P);
        if (ec_lex_float_value(P->diags, P->file, &t, &v) != 0) {
            P->errors++;
            v = 0;
        }
        e = new_expr(P, E_FLOAT, t.span);
        if (e) e->u.flit.value = v;
        return e;
    }
    case TK_CHAR: {
        uint32_t v;
        advance(P);
        if (ec_lex_char_value(P->diags, P->file, &t, &v) != 0) {
            P->errors++;
            v = 0;
        }
        e = new_expr(P, E_CHAR, t.span);
        if (e) e->u.clit.value = v;
        return e;
    }
    case TK_STRING:
        return parse_string(P);
    case TK_KW_TRUE:
    case TK_KW_FALSE:
        advance(P);
        e = new_expr(P, E_BOOL, t.span);
        if (e) e->u.blit.value = t.kind == TK_KW_TRUE;
        return e;
    case TK_KW_NULL:
        advance(P);
        return new_expr(P, E_NULL, t.span);
    case TK_IDENT:
        if (is_typename(P, &t)) {
            ec_TypeExpr *te;
            if (P->next.kind == TK_DOT) {
                /* Type.member: the member's default value */
                advance(P);
                advance(P); /* . */
                if (!at(P, TK_IDENT)) {
                    error_here(P, "expected a member name after '%.*s.'", (int)t.len, t.text);
                    return NULL;
                }
                e = new_expr(P, E_DEFAULT, span_from(P, t.span.start));
                if (!e) return NULL;
                e->u.def.te = (ec_TypeExpr *)alloc(P, sizeof *e->u.def.te);
                if (!e->u.def.te) return NULL;
                e->u.def.te->base = TK_IDENT;
                e->u.def.te->name = intern_tok(P, &t);
                e->u.def.te->span = t.span;
                e->u.def.name = intern_tok(P, &P->tok);
                e->u.def.name_span = P->tok.span;
                advance(P);
                e->span = span_from(P, t.span.start);
                return e;
            }
            if (P->next.kind != TK_LBRACE) {
                error_here(P, "'%.*s' is a type, not a value", (int)t.len, t.text);
                return NULL;
            }
            te = parse_type_base(P);
            if (!te) return NULL;
            return parse_compound(P, te, t.span.start);
        }
        advance(P);
        e = new_expr(P, E_IDENT, t.span);
        if (e) e->u.ident.name = intern_tok(P, &t);
        if (e && !e->u.ident.name) return NULL;
        return e;
    case TK_LPAREN:
        advance(P);
        e = parse_expr(P);
        if (!e) return NULL;
        if (!expect(P, TK_RPAREN, "to close '('")) return NULL;
        e->parens = 1;
        return e;
    case TK_LBRACE:
        e = new_expr(P, E_INITLIST, t.span);
        if (!e) return NULL;
        if (!parse_init_list(P, &e->u.initlist)) return NULL;
        e->span = span_from(P, t.span.start);
        return e;
    default:
        break;
    }
    if (is_builtin_type_kw(t.kind) && P->next.kind == TK_LPAREN) {
        error_here(P, "use a C-style cast such as (%s)x to convert a value",
                   ec_tok_spelling(t.kind));
        return NULL;
    }
    describe(&t, found, sizeof found);
    error_here(P, "expected an expression, found %s", found);
    return NULL;
}

static ec_Expr *parse_postfix(Parser *P) {
    ec_Pos start = P->tok.span.start;
    ec_Expr *e = parse_primary(P);
    while (e) {
        ec_Expr *n;
        if (at(P, TK_DOT_COLON) || at(P, TK_ARROW_COLON)) {
            /* Method call: x.:m(args) is x.m(&x, args) and p->:m(args) is
             * p->m(p, args), with the receiver evaluated once. */
            int arrow = at(P, TK_ARROW_COLON);
            const char *op = arrow ? "->:" : ".:";
            ec_Expr *mem, *self;
            EC_VEC(ec_Expr *) args = {NULL, 0, 0};
            advance(P);
            if (!at(P, TK_IDENT)) {
                error_here(P, "expected a method name after '%s'", op);
                return NULL;
            }
            mem = new_expr(P, E_MEMBER, span_from(P, start));
            if (!mem) return NULL;
            mem->u.member.x = e;
            mem->u.member.arrow = arrow;
            mem->u.member.name = intern_tok(P, &P->tok);
            mem->u.member.name_span = P->tok.span;
            advance(P);
            mem->span = span_from(P, start);
            if (!at(P, TK_LPAREN)) {
                error_here(P, "expected '(' after '%s%s' (the '%s' operator calls a method)", op,
                           mem->u.member.name, op);
                return NULL;
            }
            if (arrow) {
                self = e;
            } else {
                self = new_expr(P, E_UNARY, e->span);
                if (!self) return NULL;
                self->u.unary.op = TK_AMP;
                self->u.unary.x = e;
            }
            EC_VEC_PUSH(P->A, &args, self, &P->vec_err);
            advance(P);
            if (!at(P, TK_RPAREN)) {
                do {
                    ec_Expr *a = parse_assign(P);
                    if (!a) {
                        EC_VEC_FREE(P->A, &args);
                        return NULL;
                    }
                    EC_VEC_PUSH(P->A, &args, a, &P->vec_err);
                } while (accept(P, TK_COMMA));
            }
            if (!expect(P, TK_RPAREN, "to close the argument list")) {
                EC_VEC_FREE(P->A, &args);
                return NULL;
            }
            n = new_expr(P, E_CALL, span_from(P, start));
            if (!n) {
                EC_VEC_FREE(P->A, &args);
                return NULL;
            }
            n->u.call.callee = mem;
            n->u.call.method = arrow ? 2 : 1;
            n->u.call.nargs = args.count;
            n->u.call.args = (ec_Expr **)finish_vec(P, (void *)args.items, args.count, args.cap,
                                                    sizeof *args.items);
            e = n;
        } else if (at(P, TK_LPAREN)) {
            EC_VEC(ec_Expr *) args = {NULL, 0, 0};
            advance(P);
            if (!at(P, TK_RPAREN)) {
                do {
                    ec_Expr *a = parse_assign(P);
                    if (!a) {
                        EC_VEC_FREE(P->A, &args);
                        return NULL;
                    }
                    EC_VEC_PUSH(P->A, &args, a, &P->vec_err);
                } while (accept(P, TK_COMMA));
            }
            if (!expect(P, TK_RPAREN, "to close the argument list")) {
                EC_VEC_FREE(P->A, &args);
                return NULL;
            }
            n = new_expr(P, E_CALL, span_from(P, start));
            if (!n) {
                EC_VEC_FREE(P->A, &args);
                return NULL;
            }
            n->u.call.callee = e;
            n->u.call.nargs = args.count;
            n->u.call.args = (ec_Expr **)finish_vec(P, (void *)args.items, args.count, args.cap,
                                                    sizeof *args.items);
            e = n;
        } else if (at(P, TK_LBRACKET)) {
            ec_Expr *lo = NULL, *hi = NULL;
            int is_slice = 0;
            advance(P);
            if (!at(P, TK_COLON)) {
                lo = parse_expr(P);
                if (!lo) return NULL;
            }
            if (accept(P, TK_COLON)) {
                is_slice = 1;
                if (!at(P, TK_RBRACKET)) {
                    hi = parse_expr(P);
                    if (!hi) return NULL;
                }
            }
            if (!expect(P, TK_RBRACKET, "to close '['")) return NULL;
            n = new_expr(P, is_slice ? E_SLICE : E_INDEX, span_from(P, start));
            if (!n) return NULL;
            if (is_slice) {
                n->u.slice.x = e;
                n->u.slice.lo = lo;
                n->u.slice.hi = hi;
            } else {
                n->u.index.x = e;
                n->u.index.idx = lo;
            }
            e = n;
        } else if (at(P, TK_DOT) || at(P, TK_ARROW)) {
            int arrow = at(P, TK_ARROW);
            advance(P);
            if (!at(P, TK_IDENT)) {
                error_here(P, "expected a member name after '%s'", arrow ? "->" : ".");
                return NULL;
            }
            n = new_expr(P, E_MEMBER, span_from(P, start));
            if (!n) return NULL;
            n->u.member.x = e;
            n->u.member.arrow = arrow;
            n->u.member.name = intern_tok(P, &P->tok);
            n->u.member.name_span = P->tok.span;
            advance(P);
            n->span = span_from(P, start);
            e = n;
        } else if (at(P, TK_INC) || at(P, TK_DEC)) {
            ec_TokKind op = P->tok.kind;
            advance(P);
            n = new_expr(P, E_INCDEC, span_from(P, start));
            if (!n) return NULL;
            n->u.incdec.op = op;
            n->u.incdec.postfix = 1;
            n->u.incdec.x = e;
            e = n;
        } else {
            break;
        }
    }
    return e;
}

static ec_Expr *parse_unary(Parser *P) {
    ec_Token t = P->tok;
    ec_Expr *e, *x;

    if (++P->depth > MAX_DEPTH) {
        error_here(P, "expression is nested too deeply");
        P->depth--;
        return NULL;
    }

    switch (t.kind) {
    case TK_MINUS: case TK_PLUS: case TK_BANG: case TK_TILDE: case TK_AMP: case TK_STAR:
        advance(P);
        x = parse_unary(P);
        e = x ? new_expr(P, E_UNARY, span_from(P, t.span.start)) : NULL;
        if (e) {
            e->u.unary.op = t.kind;
            e->u.unary.x = x;
        }
        break;
    case TK_INC: case TK_DEC:
        advance(P);
        x = parse_unary(P);
        e = x ? new_expr(P, E_INCDEC, span_from(P, t.span.start)) : NULL;
        if (e) {
            e->u.incdec.op = t.kind;
            e->u.incdec.x = x;
        }
        break;
    case TK_KW_SIZEOF: {
        ec_TypeExpr *te;
        advance(P);
        e = NULL;
        if (!expect(P, TK_LPAREN, "after 'sizeof'")) break;
        te = parse_type_base(P);
        if (!te || !expect(P, TK_RPAREN, "after the type")) break;
        e = new_expr(P, E_SIZEOF, span_from(P, t.span.start));
        if (e) e->u.size_of.te = te;
        break;
    }
    case TK_KW_NEW: {
        ec_TypeExpr *te;
        ec_Expr *count = NULL, *arena = NULL;
        ec_InitList il;
        int has_init = 0;
        advance(P);
        e = NULL;
        memset(&il, 0, sizeof il);
        if (accept(P, TK_LPAREN)) { /* new(arena) T */
            arena = parse_expr(P);
            if (!arena || !expect(P, TK_RPAREN, "after the arena")) break;
        }
        te = parse_type_base(P);
        if (!te) break;
        if (at(P, TK_LBRACKET)) {
            advance(P);
            count = parse_expr(P);
            if (!count || !expect(P, TK_RBRACKET, "after the element count")) break;
        } else if (at(P, TK_LBRACE)) {
            if (!parse_init_list(P, &il)) break;
            has_init = 1;
        }
        e = new_expr(P, E_NEW, span_from(P, t.span.start));
        if (e) {
            e->u.new_.te = te;
            e->u.new_.arena = arena;
            e->u.new_.count = count;
            e->u.new_.init = il;
            e->u.new_.has_init = has_init;
        }
        break;
    }
    case TK_LPAREN:
        if (starts_type(P, &P->next) && P->next.kind != TK_KW_AUTO) {
            ec_TypeExpr *te;
            advance(P);
            te = parse_type_base(P);
            e = NULL;
            if (!te) break;
            if (at(P, TK_LBRACKET)) {
                error_here(P, "cannot cast to an array type");
                break;
            }
            if (!expect(P, TK_RPAREN, "to close the cast")) break;
            if (at(P, TK_LBRACE)) {
                error_at(P, span_from(P, t.span.start),
                         "C99 compound literals are written without parentheses in EasyC: "
                         "use %s{...}",
                         te->name ? te->name : ec_tok_spelling(te->base));
                break;
            }
            x = parse_unary(P);
            if (!x) break;
            e = new_expr(P, E_CAST, span_from(P, t.span.start));
            if (e) {
                e->u.cast.te = te;
                e->u.cast.x = x;
            }
            break;
        }
        e = parse_postfix(P);
        break;
    default:
        e = parse_postfix(P);
        break;
    }
    P->depth--;
    return e;
}

static ec_Expr *parse_binary(Parser *P, int min_prec) {
    ec_Pos start = P->tok.span.start;
    ec_Expr *l = parse_unary(P);
    for (;;) {
        ec_TokKind op = P->tok.kind;
        int prec = binary_prec(op);
        ec_Expr *r, *n;
        if (!l || prec == 0 || prec < min_prec) return l;
        advance(P);
        r = parse_binary(P, prec + 1);
        if (!r) return NULL;
        n = new_expr(P, E_BINARY, span_from(P, start));
        if (!n) return NULL;
        n->u.binary.op = op;
        n->u.binary.l = l;
        n->u.binary.r = r;
        l = n;
    }
}

static ec_Expr *parse_ternary(Parser *P) {
    ec_Pos start = P->tok.span.start;
    ec_Expr *c = parse_binary(P, 1), *a, *b, *e;
    if (!c || !at(P, TK_QUESTION)) return c;
    advance(P);
    a = parse_expr(P);
    if (!a || !expect(P, TK_COLON, "in conditional expression")) return NULL;
    b = parse_ternary(P);
    if (!b) return NULL;
    e = new_expr(P, E_COND, span_from(P, start));
    if (!e) return NULL;
    e->u.cond.c = c;
    e->u.cond.a = a;
    e->u.cond.b = b;
    return e;
}

static ec_Expr *parse_assign(Parser *P) {
    ec_Pos start = P->tok.span.start;
    ec_Expr *lhs = parse_ternary(P), *rhs, *e;
    ec_TokKind op = P->tok.kind;
    if (!lhs || !is_assign_op(op)) return lhs;
    advance(P);
    if (++P->depth > MAX_DEPTH) {
        error_here(P, "expression is nested too deeply");
        P->depth--;
        return NULL;
    }
    rhs = at(P, TK_LBRACE) && op == TK_ASSIGN ? parse_primary(P) : parse_assign(P);
    P->depth--;
    if (!rhs) return NULL;
    e = new_expr(P, E_ASSIGN, span_from(P, start));
    if (!e) return NULL;
    e->u.assign.op = op;
    e->u.assign.lhs = lhs;
    e->u.assign.rhs = rhs;
    return e;
}

static ec_Expr *parse_expr(Parser *P) {
    ec_Expr *e = parse_assign(P);
    if (e && at(P, TK_COMMA) && P->depth == 0) {
        /* Reported by callers that allow a comma here (arguments, initializers). */
    }
    return e;
}

/* Initializer value: a nested {...} or an expression. */
static ec_Expr *parse_init_value(Parser *P) {
    if (at(P, TK_LBRACE)) {
        ec_Expr *e;
        if (++P->depth > MAX_DEPTH) {
            error_here(P, "initializer is nested too deeply");
            P->depth--;
            return NULL;
        }
        e = parse_primary(P);
        P->depth--;
        return e;
    }
    return parse_assign(P);
}

static int parse_init_list(Parser *P, ec_InitList *out) {
    EC_VEC(ec_InitItem) items = {NULL, 0, 0};
    out->items = NULL;
    out->count = 0;
    if (!expect(P, TK_LBRACE, "to start an initializer")) return 0;
    while (!at(P, TK_RBRACE) && !at(P, TK_EOF)) {
        ec_InitItem it;
        memset(&it, 0, sizeof it);
        if (at(P, TK_DOT)) {
            ec_Pos s = P->tok.span.start;
            advance(P);
            if (!at(P, TK_IDENT)) {
                error_here(P, "expected a member name after '.'");
                goto fail;
            }
            it.desig = DESIG_FIELD;
            it.field = intern_tok(P, &P->tok);
            advance(P);
            it.desig_span = span_from(P, s);
            if (!expect(P, TK_ASSIGN, "after the designator")) goto fail;
        } else if (at(P, TK_LBRACKET)) {
            ec_Pos s = P->tok.span.start;
            advance(P);
            it.desig = DESIG_INDEX;
            it.index = parse_expr(P);
            if (!it.index || !expect(P, TK_RBRACKET, "after the index")) goto fail;
            it.desig_span = span_from(P, s);
            if (!expect(P, TK_ASSIGN, "after the designator")) goto fail;
        }
        it.value = parse_init_value(P);
        if (!it.value) goto fail;
        EC_VEC_PUSH(P->A, &items, it, &P->vec_err);
        if (!accept(P, TK_COMMA)) break;
    }
    if (!expect(P, TK_RBRACE, "to close the initializer")) goto fail;
    out->count = items.count;
    out->items = (ec_InitItem *)finish_vec(P, items.items, items.count, items.cap,
                                           sizeof *items.items);
    return 1;
fail:
    EC_VEC_FREE(P->A, &items);
    return 0;
}

/* ---- statements -------------------------------------------------------------- */

/* Parses declarators after a base type: `a = 1, b[3], c;`. The trailing `;`
 * is consumed. */
static ec_Stmt *parse_local_decl_rest(Parser *P, ec_TypeExpr *base, ec_Pos start) {
    EC_VEC(ec_VarDecl) vars = {NULL, 0, 0};
    ec_Stmt *s;
    do {
        ec_VarDecl v;
        memset(&v, 0, sizeof v);
        v.te = parse_declarator(P, base, &v.name, &v.name_span);
        if (!v.te) goto fail;
        if (accept(P, TK_ASSIGN)) {
            v.init = parse_init_value(P);
            if (!v.init) goto fail;
        }
        EC_VEC_PUSH(P->A, &vars, v, &P->vec_err);
    } while (accept(P, TK_COMMA));
    if (!expect(P, TK_SEMI, "after the declaration")) goto fail;
    s = new_stmt(P, S_DECLS, span_from(P, start));
    if (!s) goto fail;
    s->u.decls.count = vars.count;
    s->u.decls.items = (ec_VarDecl *)finish_vec(P, vars.items, vars.count, vars.cap,
                                                sizeof *vars.items);
    return s;
fail:
    EC_VEC_FREE(P->A, &vars);
    return NULL;
}

static ec_Stmt *parse_local_decl(Parser *P) {
    ec_Pos start = P->tok.span.start;
    ec_TypeExpr *base = parse_type_base(P);
    if (!base) return NULL;
    return parse_local_decl_rest(P, base, start);
}

static ec_Expr *parse_paren_cond(Parser *P, const char *what) {
    ec_Expr *e;
    char ctx[48];
    snprintf(ctx, sizeof ctx, "after '%s'", what);
    if (!expect(P, TK_LPAREN, ctx)) return NULL;
    e = parse_expr(P);
    if (!e) return NULL;
    if (!expect(P, TK_RPAREN, "after the condition")) return NULL;
    return e;
}

static ec_Stmt *parse_for(Parser *P) {
    ec_Pos start = P->tok.span.start;
    ec_Stmt *s, *init = NULL;
    advance(P); /* for */
    if (!expect(P, TK_LPAREN, "after 'for'")) return NULL;

    if (starts_type(P, &P->tok)) {
        ec_Pos dstart = P->tok.span.start;
        ec_TypeExpr *base = parse_type_base(P);
        const char *name;
        ec_Span name_span;
        ec_TypeExpr *te;
        if (!base) return NULL;
        te = parse_declarator(P, base, &name, &name_span);
        if (!te) return NULL;
        if (accept(P, TK_COLON)) {
            ec_Expr *iter = parse_expr(P);
            ec_Stmt *body;
            if (!iter || !expect(P, TK_RPAREN, "after the for-each range")) return NULL;
            body = parse_stmt(P);
            if (!body) return NULL;
            s = new_stmt(P, S_FOREACH, span_from(P, start));
            if (!s) return NULL;
            s->u.foreach.var.te = te;
            s->u.foreach.var.name = name;
            s->u.foreach.var.name_span = name_span;
            s->u.foreach.iter = iter;
            s->u.foreach.body = body;
            return s;
        }
        /* Ordinary declaration init: re-use the declarator we already read. */
        {
            EC_VEC(ec_VarDecl) vars = {NULL, 0, 0};
            ec_VarDecl v;
            memset(&v, 0, sizeof v);
            v.te = te;
            v.name = name;
            v.name_span = name_span;
            if (accept(P, TK_ASSIGN)) {
                v.init = parse_init_value(P);
                if (!v.init) return NULL;
            }
            EC_VEC_PUSH(P->A, &vars, v, &P->vec_err);
            while (accept(P, TK_COMMA)) {
                memset(&v, 0, sizeof v);
                v.te = parse_declarator(P, base, &v.name, &v.name_span);
                if (!v.te) {
                    EC_VEC_FREE(P->A, &vars);
                    return NULL;
                }
                if (accept(P, TK_ASSIGN)) {
                    v.init = parse_init_value(P);
                    if (!v.init) {
                        EC_VEC_FREE(P->A, &vars);
                        return NULL;
                    }
                }
                EC_VEC_PUSH(P->A, &vars, v, &P->vec_err);
            }
            if (!expect(P, TK_SEMI, "after the for-loop initializer")) {
                EC_VEC_FREE(P->A, &vars);
                return NULL;
            }
            init = new_stmt(P, S_DECLS, span_from(P, dstart));
            if (!init) {
                EC_VEC_FREE(P->A, &vars);
                return NULL;
            }
            init->u.decls.count = vars.count;
            init->u.decls.items = (ec_VarDecl *)finish_vec(P, vars.items, vars.count, vars.cap,
                                                           sizeof *vars.items);
        }
    } else if (!accept(P, TK_SEMI)) {
        ec_Pos istart = P->tok.span.start;
        ec_Expr *e = parse_expr(P);
        if (!e || !expect(P, TK_SEMI, "after the for-loop initializer")) return NULL;
        init = new_stmt(P, S_EXPR, span_from(P, istart));
        if (!init) return NULL;
        init->u.expr.e = e;
    }

    s = new_stmt(P, S_FOR, span_from(P, start));
    if (!s) return NULL;
    s->u.for_.init = init;
    if (!at(P, TK_SEMI)) {
        s->u.for_.cond = parse_expr(P);
        if (!s->u.for_.cond) return NULL;
    }
    if (!expect(P, TK_SEMI, "after the for-loop condition")) return NULL;
    if (!at(P, TK_RPAREN)) {
        s->u.for_.step = parse_expr(P);
        if (!s->u.for_.step) return NULL;
    }
    if (!expect(P, TK_RPAREN, "after the for-loop clauses")) return NULL;
    s->u.for_.body = parse_stmt(P);
    if (!s->u.for_.body) return NULL;
    s->span = span_from(P, start);
    return s;
}

static ec_Stmt *parse_switch(Parser *P) {
    ec_Pos start = P->tok.span.start;
    EC_VEC(ec_SwitchClause) clauses = {NULL, 0, 0};
    ec_Expr *subject;
    ec_Stmt *s;

    advance(P); /* switch */
    subject = parse_paren_cond(P, "switch");
    if (!subject || !expect(P, TK_LBRACE, "to start the switch body")) return NULL;

    while (!at(P, TK_RBRACE) && !at(P, TK_EOF)) {
        ec_SwitchClause c;
        EC_VEC(ec_Expr *) labels = {NULL, 0, 0};
        EC_VEC(ec_Stmt *) body = {NULL, 0, 0};
        memset(&c, 0, sizeof c);
        c.span = P->tok.span;
        if (!at(P, TK_KW_CASE) && !at(P, TK_KW_DEFAULT)) {
            error_here(P, "expected 'case' or 'default' in switch body");
            goto fail;
        }
        /* Stacked labels share one body. */
        while (at(P, TK_KW_CASE) || at(P, TK_KW_DEFAULT)) {
            if (accept(P, TK_KW_DEFAULT)) {
                c.is_default = 1;
            } else {
                ec_Expr *e;
                advance(P);
                e = parse_ternary(P);
                if (!e) {
                    EC_VEC_FREE(P->A, &labels);
                    goto fail;
                }
                EC_VEC_PUSH(P->A, &labels, e, &P->vec_err);
            }
            if (!expect(P, TK_COLON, "after the case label")) {
                EC_VEC_FREE(P->A, &labels);
                goto fail;
            }
        }
        while (!at(P, TK_KW_CASE) && !at(P, TK_KW_DEFAULT) && !at(P, TK_RBRACE) &&
               !at(P, TK_EOF)) {
            ec_Stmt *st = parse_stmt(P);
            if (st) EC_VEC_PUSH(P->A, &body, st, &P->vec_err);
            if (P->arena->oom) break;
        }
        c.nlabels = labels.count;
        c.labels = (ec_Expr **)finish_vec(P, (void *)labels.items, labels.count, labels.cap,
                                          sizeof *labels.items);
        c.nbody = body.count;
        c.body = (ec_Stmt **)finish_vec(P, (void *)body.items, body.count, body.cap,
                                        sizeof *body.items);
        EC_VEC_PUSH(P->A, &clauses, c, &P->vec_err);
    }
    if (!expect(P, TK_RBRACE, "to close the switch body")) goto fail;
    s = new_stmt(P, S_SWITCH, span_from(P, start));
    if (!s) goto fail;
    s->u.switch_.subject = subject;
    s->u.switch_.nclauses = clauses.count;
    s->u.switch_.clauses = (ec_SwitchClause *)finish_vec(P, clauses.items, clauses.count,
                                                         clauses.cap, sizeof *clauses.items);
    return s;
fail:
    EC_VEC_FREE(P->A, &clauses);
    return NULL;
}

static ec_Stmt *parse_stmt_inner(Parser *P) {
    ec_Token t = P->tok;
    ec_Stmt *s;
    ec_Expr *e;

    switch (t.kind) {
    case TK_LBRACE:
        return parse_block(P);
    case TK_SEMI:
        advance(P);
        return new_stmt(P, S_EMPTY, t.span);
    case TK_KW_IF: {
        ec_Stmt *then_s, *else_s = NULL;
        advance(P);
        e = parse_paren_cond(P, "if");
        if (!e) return NULL;
        then_s = parse_stmt(P);
        if (!then_s) return NULL;
        if (accept(P, TK_KW_ELSE)) {
            else_s = parse_stmt(P);
            if (!else_s) return NULL;
        }
        s = new_stmt(P, S_IF, span_from(P, t.span.start));
        if (!s) return NULL;
        s->u.if_.cond = e;
        s->u.if_.then_s = then_s;
        s->u.if_.else_s = else_s;
        return s;
    }
    case TK_KW_WHILE: {
        ec_Stmt *body;
        advance(P);
        e = parse_paren_cond(P, "while");
        if (!e) return NULL;
        body = parse_stmt(P);
        if (!body) return NULL;
        s = new_stmt(P, S_WHILE, span_from(P, t.span.start));
        if (!s) return NULL;
        s->u.while_.cond = e;
        s->u.while_.body = body;
        return s;
    }
    case TK_KW_DO: {
        ec_Stmt *body;
        advance(P);
        body = parse_stmt(P);
        if (!body) return NULL;
        if (!expect(P, TK_KW_WHILE, "after the do-while body")) return NULL;
        e = parse_paren_cond(P, "while");
        if (!e || !expect(P, TK_SEMI, "after do-while")) return NULL;
        s = new_stmt(P, S_DO, span_from(P, t.span.start));
        if (!s) return NULL;
        s->u.while_.cond = e;
        s->u.while_.body = body;
        return s;
    }
    case TK_KW_FOR:
        return parse_for(P);
    case TK_KW_SWITCH:
        return parse_switch(P);
    case TK_KW_BREAK:
    case TK_KW_CONTINUE:
        advance(P);
        s = new_stmt(P, t.kind == TK_KW_BREAK ? S_BREAK : S_CONTINUE, t.span);
        if (!s) return NULL;
        if (at(P, TK_IDENT)) {
            s->u.jump.label = intern_tok(P, &P->tok);
            s->u.jump.label_span = P->tok.span;
            advance(P);
        }
        if (!expect(P, TK_SEMI, t.kind == TK_KW_BREAK ? "after 'break'" : "after 'continue'"))
            return NULL;
        s->span = span_from(P, t.span.start);
        return s;
    case TK_KW_FALLTHROUGH:
        advance(P);
        if (!expect(P, TK_SEMI, "after 'fallthrough'")) return NULL;
        return new_stmt(P, S_FALLTHROUGH, span_from(P, t.span.start));
    case TK_KW_RETURN:
        advance(P);
        e = NULL;
        if (!at(P, TK_SEMI)) {
            e = at(P, TK_LBRACE) ? parse_init_value(P) : parse_expr(P);
            if (!e) return NULL;
        }
        if (!expect(P, TK_SEMI, "after the return statement")) return NULL;
        s = new_stmt(P, S_RETURN, span_from(P, t.span.start));
        if (s) s->u.ret.value = e;
        return s;
    case TK_KW_DEFER: {
        ec_Stmt *body;
        advance(P);
        if (at(P, TK_KW_DEFER)) {
            error_here(P, "'defer defer' is not allowed");
            return NULL;
        }
        body = parse_stmt(P);
        if (!body) return NULL;
        s = new_stmt(P, S_DEFER, span_from(P, t.span.start));
        if (s) s->u.defer.body = body;
        return s;
    }
    case TK_KW_TRY: {
        ec_Stmt *body, *handler;
        ec_VarDecl v;
        advance(P);
        memset(&v, 0, sizeof v);
        if (!at(P, TK_LBRACE)) {
            error_here(P, "expected '{' after 'try'");
            return NULL;
        }
        body = parse_block(P);
        if (!body) return NULL;
        if (!at(P, TK_KW_CATCH)) {
            error_here(P, "expected 'catch' after the try block (EasyC has no 'finally'; use "
                          "defer for cleanup)");
            return NULL;
        }
        advance(P);
        if (!expect(P, TK_LPAREN, "after 'catch'")) return NULL;
        {
            ec_TypeExpr *base = parse_type_base(P);
            if (!base) return NULL;
            v.te = parse_declarator(P, base, &v.name, &v.name_span);
            if (!v.te) return NULL;
        }
        if (!expect(P, TK_RPAREN, "after the catch variable")) return NULL;
        if (!at(P, TK_LBRACE)) {
            error_here(P, "expected '{' after 'catch (...)'");
            return NULL;
        }
        handler = parse_block(P);
        if (!handler) return NULL;
        if (at(P, TK_KW_CATCH)) {
            error_here(P, "a try statement has exactly one catch block");
            return NULL;
        }
        s = new_stmt(P, S_TRY, span_from(P, t.span.start));
        if (!s) return NULL;
        s->u.try_.body = body;
        s->u.try_.var = v;
        s->u.try_.handler = handler;
        return s;
    }
    case TK_KW_THROW:
        advance(P);
        if (at(P, TK_SEMI)) {
            error_here(P, "'throw' needs an error value, e.g. throw error{ .message = \"...\" };");
            return NULL;
        }
        e = parse_expr(P);
        if (!e || !expect(P, TK_SEMI, "after the throw statement")) return NULL;
        s = new_stmt(P, S_THROW, span_from(P, t.span.start));
        if (s) s->u.throw_.value = e;
        return s;
    case TK_KW_GOTO:
        advance(P);
        if (!at(P, TK_IDENT)) {
            error_here(P, "expected a label name after 'goto'");
            return NULL;
        }
        s = new_stmt(P, S_GOTO, t.span);
        if (!s) return NULL;
        s->u.jump.label = intern_tok(P, &P->tok);
        s->u.jump.label_span = P->tok.span;
        advance(P);
        if (!expect(P, TK_SEMI, "after 'goto'")) return NULL;
        s->span = span_from(P, t.span.start);
        return s;
    case TK_KW_CATCH:
        error_here(P, "'catch' without 'try'");
        return NULL;
    case TK_KW_ELSE:
        error_here(P, "'else' without a matching 'if'");
        return NULL;
    case TK_KW_CASE: case TK_KW_DEFAULT:
        error_here(P, "'%s' label outside of a switch", ec_tok_spelling(t.kind));
        return NULL;
    case TK_KW_STRUCT: case TK_KW_ENUM: case TK_KW_TYPEDEF:
        /* `struct X var;` is a declaration; definitions belong at the top level. */
        if (t.kind != TK_KW_TYPEDEF && P->next.kind == TK_IDENT && is_typename(P, &P->next))
            return parse_local_decl(P);
        error_here(P, "'%s' declarations are only allowed at the top level",
                   ec_tok_spelling(t.kind));
        return NULL;
    case TK_KW_IMPORT: case TK_KW_EXPORT:
        error_here(P, "'%s' is only allowed at the top level", ec_tok_spelling(t.kind));
        return NULL;
    case TK_IDENT:
        if (P->next.kind == TK_COLON && !is_typename(P, &t)) {
            ec_Stmt *inner;
            advance(P);
            advance(P);
            if (at(P, TK_RBRACE)) {
                error_here(P, "a label must be followed by a statement (write 'label: ;' at the "
                              "end of a block)");
                return NULL;
            }
            inner = parse_stmt(P);
            if (!inner) return NULL;
            if (inner->label) {
                error_at(P, t.span, "statement already has a label");
                return NULL;
            }
            inner->label = intern_tok(P, &t);
            inner->label_span = t.span;
            return inner;
        }
        break;
    default:
        break;
    }

    if (starts_type(P, &t) && !(t.kind == TK_IDENT && P->next.kind == TK_LBRACE) &&
        !at_type_member(P)) {
        return parse_local_decl(P);
    }
    if (t.kind == TK_IDENT && P->next.kind == TK_IDENT) {
        /* `Name var` where Name is not a type: almost certainly a typo. */
        error_here(P, "unknown type name '%.*s'", (int)t.len, t.text);
        return NULL;
    }

    e = parse_expr(P);
    if (!e) return NULL;
    if (!expect(P, TK_SEMI, "after the expression")) return NULL;
    s = new_stmt(P, S_EXPR, span_from(P, t.span.start));
    if (s) s->u.expr.e = e;
    return s;
}

static ec_Stmt *parse_stmt(Parser *P) {
    const char *start = P->tok.text;
    ec_Stmt *s;
    if (++P->depth > MAX_DEPTH) {
        error_here(P, "statements are nested too deeply");
        P->depth--;
        sync_stmt(P, start);
        return NULL;
    }
    s = reject_attrs(P) ? parse_stmt_inner(P) : NULL;
    P->depth--;
    /* Only the innermost failing statement resynchronizes; enclosing
     * statements just propagate the failure. */
    if (!s && P->panic) sync_stmt(P, start);
    return s;
}

static ec_Stmt *parse_block(Parser *P) {
    ec_Pos start = P->tok.span.start;
    EC_VEC(ec_Stmt *) items = {NULL, 0, 0};
    ec_Stmt *s;
    if (!expect(P, TK_LBRACE, "to start a block")) return NULL;
    while (!at(P, TK_RBRACE) && !at(P, TK_EOF)) {
        ec_Stmt *st = parse_stmt(P);
        if (st) EC_VEC_PUSH(P->A, &items, st, &P->vec_err);
        if (P->arena->oom) break;
    }
    if (!expect(P, TK_RBRACE, "to close the block")) {
        EC_VEC_FREE(P->A, &items);
        return NULL;
    }
    s = new_stmt(P, S_BLOCK, span_from(P, start));
    if (!s) {
        EC_VEC_FREE(P->A, &items);
        return NULL;
    }
    s->u.block.count = items.count;
    s->u.block.items = (ec_Stmt **)finish_vec(P, (void *)items.items, items.count, items.cap,
                                              sizeof *items.items);
    return s;
}

/* ---- top-level declarations ------------------------------------------------------ */

typedef EC_VEC(ec_Decl *) DeclVec;

static ec_Decl *new_decl(Parser *P, ec_DeclKind k, ec_Pos start, int is_export) {
    ec_Decl *d = (ec_Decl *)alloc(P, sizeof *d);
    if (d) {
        d->file = P->file;
        d->host_index = -1;
        d->unit = -1;
    }
    if (!d) return NULL;
    d->kind = k;
    d->span.start = start;
    d->span.end = start;
    d->is_export = is_export;
    return d;
}

/* ---- attributes ---------------------------------------------------------------------------- */

/* C23-style attributes: `[[name]]`, `[[a, b]]`, `[[a]] [[b]]`. No expression
 * starts with '[', so `[[` where a declaration may start is always an attribute. */
typedef struct Attrs {
    int     any;
    ec_Span span; /* of the first attribute specifier */
    int     delegate;
    ec_Span delegate_span;
} Attrs;

static int at_attrs(Parser *P) {
    return at(P, TK_LBRACKET) && P->next.kind == TK_LBRACKET;
}

static int tok_is(const ec_Token *t, const char *s) {
    size_t n = strlen(s);
    return t->kind == TK_IDENT && t->len == n && memcmp(t->text, s, n) == 0;
}

/* Parses any attribute specifiers at the current position into `a`.
 * `member` says whether the attributes appertain to a struct member, the only
 * place attributes are accepted so far. Returns 0 on error. */
static int parse_attrs(Parser *P, Attrs *a, int member) {
    memset(a, 0, sizeof *a);
    while (at_attrs(P)) {
        ec_Pos start = P->tok.span.start;
        advance(P);
        advance(P);
        if (!a->any) a->span.start = start;
        a->any = 1;
        if (!at(P, TK_RBRACKET)) { /* `[[]]` is allowed and means nothing */
            do {
                ec_Token name = P->tok;
                if (!at(P, TK_IDENT)) {
                    char found[64];
                    describe(&P->tok, found, sizeof found);
                    error_here(P, "expected an attribute name, found %s", found);
                    return 0;
                }
                advance(P);
                /* Errors below are reported and parsing goes on, so the
                 * declaration the attribute is on still parses. */
                if (at(P, TK_LPAREN)) {
                    int depth = 0;
                    error_recover(P, P->tok.span, "attribute '%.*s' takes no arguments",
                                  (int)name.len, name.text);
                    do { /* skip the balanced argument list */
                        if (at(P, TK_LPAREN)) depth++;
                        else if (at(P, TK_RPAREN)) depth--;
                        advance(P);
                    } while (depth > 0 && !at(P, TK_EOF));
                }
                if (tok_is(&name, "delegate")) {
                    if (!member) {
                        error_recover(P, name.span,
                                      "'[[delegate]]' can only be applied to a struct member");
                    } else if (a->delegate) {
                        error_recover(P, name.span, "duplicate attribute 'delegate'");
                    } else {
                        a->delegate = 1;
                        a->delegate_span = name.span;
                    }
                } else {
                    error_recover(P, name.span, "unknown attribute '%.*s'", (int)name.len,
                                  name.text);
                }
            } while (accept(P, TK_COMMA));
        }
        if (!expect(P, TK_RBRACKET, "to close the attribute (attributes end with ']]')") ||
            !expect(P, TK_RBRACKET, "to close the attribute (attributes end with ']]')"))
            return 0;
        a->span.end = P->prev.span.end;
    }
    return 1;
}

/* Attributes before declarations and statements: none apply there yet, so
 * each named attribute is reported by parse_attrs (an empty `[[]]` is fine). */
static int reject_attrs(Parser *P) {
    Attrs a;
    if (!at_attrs(P)) return 1;
    return parse_attrs(P, &a, 0);
}

static ec_Decl *parse_function_rest(Parser *P, ec_Decl *d, ec_TypeExpr *ret);

/* A struct member written as a function, `R name(params) { body }` (spec
 * 3.8.1): a function pointer member whose default value is the body. The body
 * becomes a function declaration of its own, named "Struct.name", appended
 * to `methods`. */
static int parse_method_member(Parser *P, ec_Decl *sd, const ec_TypeExpr *ret, ec_FieldDecl *f,
                               DeclVec *methods) {
    ec_Decl *m = new_decl(P, D_FUNC, P->tok.span.start, 0);
    ec_TypeExpr *te;
    char buf[256];
    size_t i;
    int n;
    if (!m) return 0;
    f->name = intern_tok(P, &P->tok);
    f->name_span = P->tok.span;
    n = snprintf(buf, sizeof buf, "%s.%s", sd->name, f->name);
    if (n < 0 || (size_t)n >= sizeof buf) {
        error_here(P, "the name '%s.%s' is too long", sd->name, f->name);
        return 0;
    }
    m->name = ec_intern(P->in, buf, (size_t)n);
    if (!m->name) {
        P->arena->oom = 1;
        return 0;
    }
    m->name_span = f->name_span;
    m->u.func.owner = sd;
    advance(P);
    if (!parse_function_rest(P, m, (ec_TypeExpr *)ret)) return 0;
    /* The member's type: a pointer to a function of the same signature. */
    te = (ec_TypeExpr *)ec_arena_dup(P->arena, ret, sizeof *ret);
    if (!te) return 0;
    te->is_funcptr = 1;
    te->nfparams = m->u.func.nparams;
    te->fparams = (ec_TypeExpr **)alloc(P, (te->nfparams + 1) * sizeof *te->fparams);
    if (!te->fparams) return 0;
    for (i = 0; i < te->nfparams; i++) te->fparams[i] = m->u.func.params[i].te;
    f->te = te;
    f->method = m;
    EC_VEC_PUSH(P->A, methods, m, &P->vec_err);
    return 1;
}

static int parse_struct_def(Parser *P, ec_Decl *d, DeclVec *methods) {
    EC_VEC(ec_FieldDecl) fields = {NULL, 0, 0};
    if (!expect(P, TK_LBRACE, "to start the struct body")) return 0;
    while (!at(P, TK_RBRACE) && !at(P, TK_EOF)) {
        ec_TypeExpr *base;
        Attrs attrs;
        if (!parse_attrs(P, &attrs, 1)) goto fail;
        base = parse_type_base(P);
        if (!base) goto fail;
        if (at(P, TK_IDENT) && P->next.kind == TK_LPAREN) {
            ec_FieldDecl f;
            memset(&f, 0, sizeof f);
            f.delegate = attrs.delegate;
            f.delegate_span = attrs.delegate_span;
            if (!parse_method_member(P, d, base, &f, methods)) goto fail;
            EC_VEC_PUSH(P->A, &fields, f, &P->vec_err);
            accept(P, TK_SEMI); /* optional after the body, as in C++ */
            continue;
        }
        do {
            ec_FieldDecl f;
            memset(&f, 0, sizeof f);
            f.delegate = attrs.delegate;
            f.delegate_span = attrs.delegate_span;
            f.te = parse_declarator_ex(P, base, &f.name, &f.name_span, 1);
            if (!f.te) goto fail;
            if (accept(P, TK_ASSIGN)) {
                f.init = parse_init_value(P);
                if (!f.init) goto fail;
            }
            EC_VEC_PUSH(P->A, &fields, f, &P->vec_err);
        } while (accept(P, TK_COMMA));
        if (!expect(P, TK_SEMI, "after the struct member")) goto fail;
    }
    if (!expect(P, TK_RBRACE, "to close the struct body")) goto fail;
    if (!expect(P, TK_SEMI, "after the struct definition")) goto fail;
    d->u.struct_.nfields = fields.count;
    d->u.struct_.fields = (ec_FieldDecl *)finish_vec(P, fields.items, fields.count, fields.cap,
                                                     sizeof *fields.items);
    return 1;
fail:
    EC_VEC_FREE(P->A, &fields);
    return 0;
}

static int parse_enum_def(Parser *P, ec_Decl *d) {
    EC_VEC(ec_EnumItem) items = {NULL, 0, 0};
    if (!expect(P, TK_LBRACE, "to start the enum body")) return 0;
    while (!at(P, TK_RBRACE) && !at(P, TK_EOF)) {
        ec_EnumItem it;
        memset(&it, 0, sizeof it);
        if (!at(P, TK_IDENT)) {
            char found[64];
            describe(&P->tok, found, sizeof found);
            error_here(P, "expected an enum member name, found %s", found);
            goto fail;
        }
        it.name = intern_tok(P, &P->tok);
        it.name_span = P->tok.span;
        advance(P);
        if (accept(P, TK_ASSIGN)) {
            it.value = parse_ternary(P);
            if (!it.value) goto fail;
        }
        EC_VEC_PUSH(P->A, &items, it, &P->vec_err);
        if (!accept(P, TK_COMMA)) break;
    }
    if (!expect(P, TK_RBRACE, "to close the enum body")) goto fail;
    if (!expect(P, TK_SEMI, "after the enum definition")) goto fail;
    d->u.enum_.nitems = items.count;
    d->u.enum_.items = (ec_EnumItem *)finish_vec(P, items.items, items.count, items.cap,
                                                 sizeof *items.items);
    return 1;
fail:
    EC_VEC_FREE(P->A, &items);
    return 0;
}

static ec_Decl *parse_typedef(Parser *P, ec_Pos start, int is_export) {
    ec_Decl *d = new_decl(P, D_TYPEDEF, start, is_export);
    ec_TypeExpr *base;
    if (!d) return NULL;
    advance(P); /* typedef */
    if ((at(P, TK_KW_STRUCT) || at(P, TK_KW_ENUM)) && P->next.kind == TK_LBRACE) {
        error_here(P, "anonymous struct and enum typedefs are not needed: write "
                      "'struct Name { ... };' and use Name directly");
        return NULL;
    }
    base = parse_type_base(P);
    if (!base) return NULL;
    if (at(P, TK_LPAREN)) {
        /* Function pointer: R (*Name)(params) */
        if (!parse_funcptr_rest(P, base, &d->name, &d->name_span, "type name")) return NULL;
        d->u.typedef_.te = base;
    } else {
        d->u.typedef_.te = parse_declarator(P, base, &d->name, &d->name_span);
        if (!d->u.typedef_.te) return NULL;
    }
    if (!expect(P, TK_SEMI, "after the typedef")) return NULL;
    d->span = span_from(P, start);
    return d;
}

static ec_Decl *parse_function_rest(Parser *P, ec_Decl *d, ec_TypeExpr *ret) {
    EC_VEC(ec_Param) params = {NULL, 0, 0};
    d->kind = D_FUNC;
    d->u.func.ret = ret;
    advance(P); /* ( */
    if (at(P, TK_KW_VOID) && P->next.kind == TK_RPAREN) advance(P);
    if (!at(P, TK_RPAREN)) {
        do {
            ec_Param p;
            ec_TypeExpr *base;
            memset(&p, 0, sizeof p);
            if (at(P, TK_ELLIPSIS)) {
                error_here(P, "variadic functions are not supported");
                goto fail;
            }
            base = parse_type_base(P);
            if (!base) goto fail;
            p.te = parse_declarator_ex(P, base, &p.name, &p.name_span, 1);
            if (!p.te) goto fail;
            EC_VEC_PUSH(P->A, &params, p, &P->vec_err);
        } while (accept(P, TK_COMMA));
    }
    if (!expect(P, TK_RPAREN, "to close the parameter list")) goto fail;
    if (at(P, TK_SEMI)) {
        if (d->u.func.owner)
            error_here(P, "struct member '%s' is written as a function but has no body; "
                          "declare a function pointer member as 'R (*%s)(params)'",
                       d->name + strlen(d->u.func.owner->name) + 1,
                       d->name + strlen(d->u.func.owner->name) + 1);
        else
            error_here(P, "function '%s' has no body (EasyC has no forward declarations; "
                          "functions can be used before they are defined)",
                       d->name);
        goto fail;
    }
    d->u.func.nparams = params.count;
    d->u.func.params = (ec_Param *)finish_vec(P, params.items, params.count, params.cap,
                                              sizeof *params.items);
    params.items = NULL;
    params.cap = 0;
    d->u.func.body = parse_block(P);
    if (!d->u.func.body) return NULL;
    d->span = span_from(P, d->span.start);
    return d;
fail:
    EC_VEC_FREE(P->A, &params);
    return NULL;
}

/* Parses one top-level declaration and appends it (and any extra variables
 * from `int a, b;`) to `out`. Returns 0 on error. */
/* At `name (`: does a `{` follow the matching `)`? Then this is a function
 * definition missing its return type, not a call. */
static int untyped_function(Parser *P) {
    ec_Lexer save = P->lex;
    int depth = 1, errors = P->errors, result = 0;
    ec_Token t;
    size_t ndiags = P->diags->count;
    for (;;) {
        t = ec_lex_next(&P->lex);
        if (t.kind == TK_EOF) break;
        if (t.kind == TK_LPAREN) depth++;
        else if (t.kind == TK_RPAREN && --depth == 0) {
            t = ec_lex_next(&P->lex);
            result = t.kind == TK_LBRACE;
            break;
        }
    }
    /* Lexing ahead must not report anything twice. */
    ec_diag_truncate(P->diags, ndiags);
    P->errors = errors;
    P->lex = save;
    return result;
}

/* A statement at the top level: top-level code (D_STMT). */
static int parse_top_stmt(Parser *P, ec_Pos start, DeclVec *out) {
    ec_Decl *d;
    const char *at_start = P->tok.text;
    ec_Stmt *s = parse_stmt(P);
    if (!s) {
        /* parse_stmt reported the error and resynchronized; make sure the
         * parse moves on (it stops before a '}' it did not open). */
        if (P->tok.text == at_start && !at(P, TK_EOF)) advance(P);
        return 1;
    }
    d = new_decl(P, D_STMT, start, 0);
    if (!d) return 0;
    d->u.stmt = s;
    d->span = span_from(P, start);
    EC_VEC_PUSH(P->A, out, d, &P->vec_err);
    return 1;
}

static int parse_top_decl(Parser *P, DeclVec *out) {
    ec_Pos start = P->tok.span.start;
    int is_export;
    ec_TypeExpr *base;
    ec_Decl *d;

    if (!reject_attrs(P)) return 0;
    is_export = accept(P, TK_KW_EXPORT);

    if (at(P, TK_SEMI)) {
        advance(P);
        return 1;
    }
    if (at(P, TK_KW_IMPORT)) {
        advance(P);
        if (!at(P, TK_STRING)) {
            error_here(P, "expected a file path string after 'import'");
            return 0;
        }
        d = new_decl(P, D_IMPORT, start, is_export);
        if (!d) return 0;
        d->u.import.path = P->tok.text;
        d->u.import.len = P->tok.len;
        advance(P);
        if (!expect(P, TK_SEMI, "after the import")) return 0;
        d->span = span_from(P, start);
        EC_VEC_PUSH(P->A, out, d, &P->vec_err);
        return 1;
    }
    if (at(P, TK_KW_TYPEDEF)) {
        d = parse_typedef(P, start, is_export);
        if (!d) return 0;
        EC_VEC_PUSH(P->A, out, d, &P->vec_err);
        return 1;
    }
    if ((at(P, TK_KW_STRUCT) || at(P, TK_KW_ENUM)) && P->next.kind == TK_IDENT) {
        ec_TokKind k = P->tok.kind;
        ec_Token name;
        advance(P);
        name = P->tok;
        if (P->next.kind == TK_LBRACE) {
            advance(P);
            d = new_decl(P, k == TK_KW_STRUCT ? D_STRUCT : D_ENUM, start, is_export);
            if (!d) return 0;
            d->name = intern_tok(P, &name);
            d->name_span = name.span;
            {
                DeclVec methods = {NULL, 0, 0};
                size_t i;
                int ok = k == TK_KW_STRUCT ? parse_struct_def(P, d, &methods)
                                           : parse_enum_def(P, d);
                if (ok) {
                    d->span = span_from(P, start);
                    EC_VEC_PUSH(P->A, out, d, &P->vec_err);
                    /* Member bodies follow their struct, exported with it. */
                    for (i = 0; i < methods.count; i++) {
                        methods.items[i]->is_export = is_export;
                        EC_VEC_PUSH(P->A, out, methods.items[i], &P->vec_err);
                    }
                }
                EC_VEC_FREE(P->A, &methods);
                return ok;
            }
        }
        if (P->next.kind == TK_SEMI) {
            error_at(P, name.span, "forward declarations are not needed in EasyC");
            return 0;
        }
        /* `struct X var;` - a variable or function using the type. */
    }
    /* `Name{...}` starts a compound literal and `Name.member` a member's
     * default value (expressions), not declarations. */
    if (!starts_type(P, &P->tok) || (at(P, TK_IDENT) && P->next.kind == TK_LBRACE) ||
        at_type_member(P)) {
        char found[64];
        describe(&P->tok, found, sizeof found);
        if (at(P, TK_IDENT) && P->next.kind == TK_LPAREN && untyped_function(P)) {
            error_here(P, "expected a declaration; functions need a return type (e.g. 'void "
                          "%.*s(...)')",
                       (int)P->tok.len, P->tok.text);
            return 0;
        }
        if (is_export) {
            error_here(P, "only declarations can be exported, found %s", found);
            return 0;
        }
        if (!P->decls_only && !at(P, TK_RBRACE)) return parse_top_stmt(P, start, out);
        if (at(P, TK_IDENT) && (P->next.kind == TK_IDENT || P->next.kind == TK_STAR)) {
            error_here(P, "unknown type name '%.*s'", (int)P->tok.len, P->tok.text);
        } else if (at(P, TK_KW_IF) || at(P, TK_KW_FOR) || at(P, TK_KW_WHILE) ||
                   at(P, TK_KW_RETURN) || at(P, TK_IDENT) || at(P, TK_LBRACE)) {
            error_here(P, "expected a declaration; statements are not allowed here");
        } else {
            error_here(P, "expected a declaration, found %s", found);
        }
        return 0;
    }
    base = parse_type_base(P);
    if (!base) return 0;

    if (at(P, TK_IDENT) && P->next.kind == TK_LPAREN) {
        d = new_decl(P, D_FUNC, start, is_export);
        if (!d) return 0;
        d->name = intern_tok(P, &P->tok);
        d->name_span = P->tok.span;
        advance(P);
        if (!parse_function_rest(P, d, base)) return 0;
        EC_VEC_PUSH(P->A, out, d, &P->vec_err);
        return 1;
    }

    do {
        d = new_decl(P, D_VAR, start, is_export);
        if (!d) return 0;
        d->u.var.te = parse_declarator(P, base, &d->u.var.name, &d->u.var.name_span);
        if (!d->u.var.te) return 0;
        d->name = d->u.var.name;
        d->name_span = d->u.var.name_span;
        d->u.var.is_export = is_export;
        if (accept(P, TK_ASSIGN)) {
            d->u.var.init = parse_init_value(P);
            if (!d->u.var.init) return 0;
        }
        d->span = span_from(P, start);
        EC_VEC_PUSH(P->A, out, d, &P->vec_err);
    } while (accept(P, TK_COMMA));
    if (!expect(P, TK_SEMI, "after the global variable")) return 0;
    return 1;
}

int ec_parse(ec_Arena *arena, ec_Interns *interns, ec_DiagList *diags, const char *file,
             const char *src, size_t len, const ec_Ast *prelude, const char *const *types,
             size_t ntypes, uint32_t first_line, unsigned flags, ec_Ast *out) {
    Parser P;
    DeclVec decls = {NULL, 0, 0};

    memset(&P, 0, sizeof P);
    P.decls_only = (flags & EC_PARSE_DECLS_ONLY) != 0;
    P.arena = arena;
    P.A = arena->A;
    P.in = interns;
    P.diags = diags;
    P.file = file;
    ec_ptrmap_init(&P.typenames, P.A);

    memset(out, 0, sizeof *out);
    out->file = file;

    {
        /* Built-in struct types are ordinary type names. */
        static const char *const builtin_types[] = {"error", "StringBuilder", "BytesBuilder", "Bytes", "Arena"};
        size_t i;
        for (i = 0; i < sizeof builtin_types / sizeof builtin_types[0]; i++) {
            const char *n = ec_intern(P.in, builtin_types[i], strlen(builtin_types[i]));
            if (!n || ec_ptrmap_put(&P.typenames, n, (void *)n) != 0) arena->oom = 1;
        }
    }
    if (prelude) {
        /* Types declared by the host are type names here too. */
        size_t i;
        for (i = 0; i < prelude->ndecls; i++) {
            const ec_Decl *d = prelude->decls[i];
            if ((d->kind == D_STRUCT || d->kind == D_ENUM || d->kind == D_TYPEDEF) && d->name &&
                ec_ptrmap_put(&P.typenames, d->name, (void *)d->name) != 0)
                arena->oom = 1;
        }
    }
    {
        /* Types exported by the imported files. */
        size_t i;
        for (i = 0; i < ntypes; i++)
            if (ec_ptrmap_put(&P.typenames, types[i], (void *)types[i]) != 0) arena->oom = 1;
    }
    scan_top(arena, interns, file, src, len, &P.typenames, NULL, 0);

    ec_lex_init(&P.lex, file, src, len, diags);
    P.lex.cur.line = first_line;
    P.next = lex_skip_errors(&P);
    advance(&P);

    while (!at(&P, TK_EOF) && P.errors <= MAX_ERRORS && !arena->oom) {
        if (!parse_top_decl(&P, &decls)) sync_top(&P);
    }
    if (P.errors > MAX_ERRORS) {
        ec_diag_add(diags, EC_SEV_ERROR, file, P.tok.span.start.line, P.tok.span.start.col, 0, 0,
                    "too many errors; stopping");
    }

    out->ndecls = decls.count;
    out->decls = (ec_Decl **)finish_vec(&P, (void *)decls.items, decls.count, decls.cap,
                                        sizeof *decls.items);
    ec_ptrmap_free(&P.typenames);
    return P.errors ? -1 : 0;
}
