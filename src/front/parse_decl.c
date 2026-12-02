/*
 * parse_decl.c - top-level declarations (spec 4, 3.8, 10, 11) and ec_parse.
 */
#include "front/parse_internal.h"

#include <string.h>

static ec_NodeList decl_branch(Parser *P);
static ec_Node    *declaration(Parser *P);

/* Skip to the next token that can start a top-level declaration. */
static void sync_decl(Parser *P) {
    int depth = 0;
    for (;;) {
        ec_Token *t = p_tok(P);
        if (t->kind == EC_TK_EOF) break;
        if (depth == 0 && (t->flags & EC_TOKF_LINE_START)) {
            switch (t->kind) {
            case EC_TK_KW_LET:
            case EC_TK_KW_FN:
            case EC_TK_KW_STRUCT:
            case EC_TK_KW_UNION:
            case EC_TK_KW_ENUM:
            case EC_TK_KW_NAMESPACE:
            case EC_TK_KW_USING:
            case EC_TK_KW_DEFINE:
            case EC_TK_KW_EXPORT:
            case EC_TK_KW_IF: goto done;
            default: break;
            }
        }
        if (t->kind == EC_TK_LBRACE) depth++;
        else if (t->kind == EC_TK_RBRACE) {
            if (depth == 0) break; /* closes an enclosing namespace */
            depth--;
        } else if (t->kind == EC_TK_SEMI && depth == 0) {
            p_next(P);
            break;
        }
        p_next(P);
    }
done:
    P->panic = 0;
}

/* Declarations up to '}' (or EOF when top_level). */
static ec_NodeList decl_list(Parser *P, int top_level) {
    size_t mark = p_mark(P);
    while (!p_at(P, EC_TK_EOF) && !P->oom && (top_level || !p_at(P, EC_TK_RBRACE))) {
        size_t before = P->pos;
        ec_Node *d;
        if (top_level && p_at(P, EC_TK_RBRACE)) {
            p_error_at(P, p_tok(P), "unmatched '}'");
            p_next(P);
            P->panic = 0;
            continue;
        }
        d = declaration(P);
        if (d) p_push(P, d);
        if (P->panic) sync_decl(P);
        if (P->pos == before) p_next(P);
    }
    return p_list(P, mark);
}

static ec_NodeList decl_branch(Parser *P) {
    ec_NodeList l;
    l.items = NULL;
    l.count = 0;
    if (!p_expect(P, EC_TK_LBRACE, NULL)) return l;
    if (!p_enter(P)) return l;
    l = decl_list(P, 0);
    p_expect(P, EC_TK_RBRACE, "to close the block");
    p_leave(P);
    return l;
}

/* struct Name [<T, ...>] { fields } / union ... */
static ec_Node *struct_decl(Parser *P, uint32_t flags) {
    int is_union = p_at(P, EC_TK_KW_UNION);
    ec_Node *n = p_node(P, is_union ? EC_NK_UNION : EC_NK_STRUCT, P->pos);
    ec_Token *name;
    p_next(P);
    n->flags |= flags;
    name = p_expect(P, EC_TK_IDENT, is_union ? "(union name)" : "(struct name)");
    if (!name) return n;
    n->name = p_name(P, name);
    if (p_accept(P, EC_TK_LT)) {
        size_t mark = p_mark(P);
        for (;;) {
            ec_Token *g = p_expect(P, EC_TK_IDENT, "(generic parameter name)");
            ec_Node *gp;
            if (!g) break;
            gp = p_node(P, EC_NK_GENERIC_PARAM, P->pos - 1);
            gp->name = p_name(P, g);
            p_push(P, gp);
            if (!p_accept(P, EC_TK_COMMA)) break;
        }
        n->list2 = p_list(P, mark);
        p_expect_gt(P);
    }
    n->list = p_fields(P);
    if (p_at(P, EC_TK_SEMI)) {
        p_error_at(P, p_tok(P), "type declarations do not end with ';'");
        p_next(P);
    }
    p_finish(P, n);
    return n;
}

static ec_Node *enum_decl(Parser *P, uint32_t flags) {
    ec_Node *n = p_node(P, EC_NK_ENUM, P->pos);
    ec_Token *name;
    size_t mark;
    p_next(P);
    n->flags |= flags;
    name = p_expect(P, EC_TK_IDENT, "(enum name)");
    if (!name) return n;
    n->name = p_name(P, name);
    if (!p_expect(P, EC_TK_LBRACE, NULL)) return n;
    mark = p_mark(P);
    while (!p_at(P, EC_TK_RBRACE) && !p_at(P, EC_TK_EOF)) {
        ec_Node *m = p_node(P, EC_NK_ENUM_MEMBER, P->pos);
        ec_Token *mn = p_expect(P, EC_TK_IDENT, "(enum member)");
        if (!mn) break;
        m->name = p_name(P, mn);
        if (p_accept(P, EC_TK_ASSIGN)) m->a = p_expr(P);
        p_finish(P, m);
        p_push(P, m);
        if (!p_accept(P, EC_TK_COMMA)) break;
    }
    n->list = p_list(P, mark);
    p_expect(P, EC_TK_RBRACE, "to close the enum");
    if (p_at(P, EC_TK_SEMI)) {
        p_error_at(P, p_tok(P), "type declarations do not end with ';'");
        p_next(P);
    }
    p_finish(P, n);
    return n;
}

/* a::b::c as a TYPE_PATH of plain names */
static ec_Node *name_path(Parser *P) {
    size_t mark = p_mark(P);
    ec_Node *path = p_node(P, EC_NK_TYPE_PATH, P->pos);
    for (;;) {
        ec_Token *t = p_expect(P, EC_TK_IDENT, NULL);
        ec_Node *seg;
        if (!t) break;
        seg = p_node(P, EC_NK_SEGMENT, P->pos - 1);
        seg->name = p_name(P, t);
        p_push(P, seg);
        if (!(p_at(P, EC_TK_COLONCOLON) && p_kind(P, 1) == EC_TK_IDENT)) break;
        p_next(P);
    }
    path->list = p_list(P, mark);
    p_finish(P, path);
    return path;
}

static ec_Node *namespace_decl(Parser *P, uint32_t flags) {
    ec_Node *n = p_node(P, EC_NK_NAMESPACE, P->pos);
    p_next(P);
    n->flags |= flags;
    n->a = name_path(P);
    if (P->panic) return n;
    n->list = decl_branch(P);
    p_finish(P, n);
    return n;
}

/* using a::b; | using namespace a::b; | using enum E; | using struct S; |
 * using alias = a::b; */
ec_Node *p_using(Parser *P) {
    ec_Node *n = p_node(P, EC_NK_USING, P->pos);
    p_next(P);
    if (p_accept(P, EC_TK_KW_NAMESPACE)) {
        n->op = EC_USING_NAMESPACE;
        n->a = name_path(P);
    } else if (p_accept(P, EC_TK_KW_ENUM)) {
        n->op = EC_USING_ENUM;
        n->a = p_type_path(P);
    } else if (p_accept(P, EC_TK_KW_STRUCT)) {
        n->op = EC_USING_STRUCT;
        n->a = p_type_path(P);
    } else if (p_at(P, EC_TK_IDENT) && p_kind(P, 1) == EC_TK_ASSIGN) {
        n->op = EC_USING_ALIAS;
        n->name = p_name(P, p_next(P));
        p_next(P);
        n->a = p_type_path(P);
    } else {
        n->op = EC_USING_NAME;
        n->a = p_type_path(P);
    }
    p_expect(P, EC_TK_SEMI, "after the using declaration");
    p_finish(P, n);
    return n;
}

/* define name!(params) { body }. The body is kept as raw tokens; it is
 * parsed when the macro is expanded (milestone 6). */
static ec_Node *define_decl(Parser *P, uint32_t flags) {
    ec_Node *n = p_node(P, EC_NK_DEFINE, P->pos);
    ec_Token *name;
    size_t mark, first;
    int depth;

    p_next(P);
    n->flags |= flags;
    name = p_expect(P, EC_TK_MACRO, "(macro name, like 'name!')");
    if (!name) return n;
    n->name = p_name(P, name);

    p_expect(P, EC_TK_LPAREN, "to open the macro parameters");
    mark = p_mark(P);
    while (!p_at(P, EC_TK_RPAREN) && !p_at(P, EC_TK_EOF) && !P->panic) {
        ec_Node *param = p_node(P, EC_NK_MACRO_PARAM, P->pos);
        ec_Token *pn;
        param->op = EC_MPARAM_EXPR;
        if (p_at(P, EC_TK_IDENT) && p_kind(P, 1) == EC_TK_IDENT) {
            ec_Token *k = p_next(P);
            size_t len = k->len;
            const char *s = P->src + k->off;
            if (len == 4 && memcmp(s, "type", 4) == 0) param->op = EC_MPARAM_TYPE;
            else if (len == 5 && memcmp(s, "ident", 5) == 0) param->op = EC_MPARAM_IDENT;
            else if (len == 5 && memcmp(s, "block", 5) == 0) param->op = EC_MPARAM_BLOCK;
            else if (len == 4 && memcmp(s, "expr", 4) == 0) param->op = EC_MPARAM_EXPR;
            else p_error_at(P, k, "unknown macro parameter kind '%.*s' (expected type, ident, block or expr)",
                            (int)len, s);
        }
        pn = p_expect(P, EC_TK_IDENT, "(parameter name)");
        if (pn) param->name = p_name(P, pn);
        p_finish(P, param);
        p_push(P, param);
        if (!p_accept(P, EC_TK_COMMA)) break;
    }
    n->list = p_list(P, mark);
    p_expect(P, EC_TK_RPAREN, "to close the macro parameters");
    if (!p_expect(P, EC_TK_LBRACE, "to open the macro body")) return n;

    first = P->pos;
    depth = 0;
    for (;;) {
        int k = p_tok(P)->kind;
        if (k == EC_TK_EOF) {
            p_error_unexpected(P, "'}' to close the macro body");
            break;
        }
        if (k == EC_TK_LBRACE) depth++;
        else if (k == EC_TK_RBRACE && depth-- == 0) break;
        p_next(P);
    }
    n->lit.toks.first = (uint32_t)first;
    n->lit.toks.end = (uint32_t)P->pos;
    p_accept(P, EC_TK_RBRACE);
    p_finish(P, n);
    return n;
}

static ec_Node *include_decl(Parser *P) {
    ec_Node *n = p_node(P, EC_NK_INCLUDE, P->pos);
    ec_Token *s;
    p_next(P);
    p_expect(P, EC_TK_LPAREN, "after 'include!'");
    s = p_expect(P, EC_TK_STRING, "(the module path)");
    if (s) {
        n->lit.str.s = s->v.str.s;
        n->lit.str.n = s->v.str.n;
    }
    p_expect(P, EC_TK_RPAREN, "to close 'include!'");
    p_expect(P, EC_TK_SEMI, "after 'include!(...)'");
    p_finish(P, n);
    return n;
}

static int is_macro(Parser *P, const char *name) {
    ec_Token *t = p_tok(P);
    size_t n = strlen(name);
    return t->kind == EC_TK_MACRO && t->len == n + 1 && memcmp(P->src + t->off, name, n) == 0;
}

static ec_Node *declaration(Parser *P) {
    uint32_t flags = 0;
    ec_Token *t;
    ec_Node *n;

    if (!p_enter(P)) return NULL;
    if (p_accept(P, EC_TK_KW_EXPORT)) flags |= EC_NF_EXPORT;
    t = p_tok(P);

    switch (t->kind) {
    case EC_TK_KW_LET:
        n = p_let(P, flags, 0);
        p_expect(P, EC_TK_SEMI, "after the declaration");
        p_finish(P, n);
        break;
    case EC_TK_KW_FN: n = p_fn_decl(P, flags); break;
    case EC_TK_KW_STRUCT:
    case EC_TK_KW_UNION: n = struct_decl(P, flags); break;
    case EC_TK_KW_ENUM: n = enum_decl(P, flags); break;
    case EC_TK_KW_NAMESPACE: n = namespace_decl(P, flags); break;
    case EC_TK_KW_DEFINE: n = define_decl(P, flags); break;
    case EC_TK_KW_USING:
        if (flags) p_error_at(P, t, "'using' cannot be exported");
        n = p_using(P);
        break;
    case EC_TK_KW_IF:
        if (p_kind(P, 1) == EC_TK_KW_CONST) {
            if (flags) p_error_at(P, t, "'if const' cannot be exported; export the declarations inside it");
            n = p_if_const(P, decl_branch);
            break;
        }
        /* fallthrough */
    default:
        if (is_macro(P, "include")) {
            if (flags) p_error_at(P, t, "'include!' cannot be exported");
            n = include_decl(P);
            break;
        }
        if (flags) {
            p_error_unexpected(P, "a declaration after 'export'");
        } else {
            p_error_unexpected(P, "a declaration (statements belong inside 'fn main()')");
        }
        n = NULL;
        break;
    }
    p_leave(P);
    return n;
}

ec_ParseResult ec_parse(ec_Alloc *A, ec_Arena *arena, ec_DiagList *diags, const char *file,
                        const char *src, ec_TokenArray *tokens) {
    Parser P;
    ec_ParseResult r;
    ec_Node *m;

    memset(&P, 0, sizeof P);
    P.A = A;
    P.arena = arena;
    P.diags = diags;
    P.file = file;
    P.src = src ? src : "";
    P.toks = tokens->items;
    P.ntoks = tokens->count;

    m = p_node(&P, EC_NK_MODULE, 0);
    m->list = decl_list(&P, 1);
    p_finish(&P, m);
    if (m->span.end_line == 0) { /* empty file */
        m->span.end_line = m->span.line;
        m->span.end_col = m->span.col;
    }

    ec_mem_free(A, P.scratch, P.scratch_cap * sizeof *P.scratch);
    r.module = P.oom ? NULL : m;
    r.incomplete = P.incomplete || tokens->incomplete;
    r.oom = P.oom;
    return r;
}
