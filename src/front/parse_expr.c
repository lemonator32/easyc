/*
 * parse_expr.c - expressions (spec 5).
 *
 * Precedence, lowest first: assignment (right), ?: (right), ?? (right),
 * ||, &&, |, ^, &, == !=, < <= > >=, << >>, + -, * / %, unary, postfix.
 */
#include "front/parse_internal.h"

#include <string.h>

static int binary_prec(int k) {
    switch (k) {
    case EC_TK_OROR: return 1;
    case EC_TK_ANDAND: return 2;
    case EC_TK_PIPE: return 3;
    case EC_TK_CARET: return 4;
    case EC_TK_AMP: return 5;
    case EC_TK_EQ:
    case EC_TK_NE: return 6;
    case EC_TK_LT:
    case EC_TK_LE:
    case EC_TK_GT:
    case EC_TK_GE: return 7;
    case EC_TK_SHL:
    case EC_TK_SHR: return 8;
    case EC_TK_PLUS:
    case EC_TK_MINUS: return 9;
    case EC_TK_STAR:
    case EC_TK_SLASH:
    case EC_TK_PERCENT: return 10;
    default: return 0;
    }
}

static int is_assign_op(int k) {
    switch (k) {
    case EC_TK_ASSIGN:
    case EC_TK_PLUS_ASSIGN:
    case EC_TK_MINUS_ASSIGN:
    case EC_TK_STAR_ASSIGN:
    case EC_TK_SLASH_ASSIGN:
    case EC_TK_PERCENT_ASSIGN:
    case EC_TK_AMP_ASSIGN:
    case EC_TK_PIPE_ASSIGN:
    case EC_TK_CARET_ASSIGN:
    case EC_TK_SHL_ASSIGN:
    case EC_TK_SHR_ASSIGN: return 1;
    default: return 0;
    }
}

/* ---- paths and type-headed literals -------------------------------------- */

static ec_Node *expr_path(Parser *P) {
    size_t start = P->pos, mark = p_mark(P);
    ec_Node *path = p_node(P, EC_NK_PATH, start);
    int first = 1;

    if (p_accept(P, EC_TK_COLONCOLON)) path->flags |= EC_NF_LEADING;
    for (;;) {
        ec_Token *t = p_tok(P);
        ec_Node *seg;
        if (!(t->kind == EC_TK_IDENT ||
              (first && !(path->flags & EC_NF_LEADING) && ec_tk_is_type_kw(t->kind)))) {
            p_error_unexpected(P, "a name");
            break;
        }
        seg = p_node(P, EC_NK_SEGMENT, P->pos);
        seg->name = p_name(P, p_next(P));
        p_push(P, seg);
        first = 0;
        if (!p_at(P, EC_TK_COLONCOLON)) break;
        if (p_kind(P, 1) == EC_TK_LT) { /* turbofish: name::<T> */
            p_next(P);
            p_next(P);
            seg->flags |= EC_NF_TURBOFISH;
            p_generic_args(P, seg);
            if (p_at(P, EC_TK_COLONCOLON) && p_kind(P, 1) == EC_TK_IDENT) {
                p_next(P);
                continue;
            }
            break;
        }
        if (p_kind(P, 1) == EC_TK_IDENT) {
            p_next(P);
            continue;
        }
        p_next(P);
        p_error_unexpected(P, "a name after '::'");
        break;
    }
    path->list = p_list(P, mark);
    p_finish(P, path);
    return path;
}

/* Expressions that can be reinterpreted as a type when followed by '{'
 * (Point{...}, Point[3]{...}). */
static int type_like(const ec_Node *e) {
    if (!e || (e->flags & EC_NF_PAREN)) return 0;
    if (e->kind == EC_NK_PATH) return !(e->flags & EC_NF_LEADING);
    if (e->kind == EC_NK_INDEX) return type_like(e->a);
    return 0;
}

static ec_Node *to_type(Parser *P, ec_Node *e) {
    ec_Node *t;
    if (e->kind == EC_NK_PATH) {
        t = ec_node_new(P->arena, EC_NK_TYPE_PATH);
        if (!t) {
            P->oom = 1;
            return e;
        }
        t->span = e->span;
        t->list = e->list;
        return t;
    }
    t = ec_node_new(P->arena, EC_NK_TYPE_ARRAY); /* INDEX */
    if (!t) {
        P->oom = 1;
        return e;
    }
    t->span = e->span;
    t->a = to_type(P, e->a);
    t->b = e->b;
    return t;
}

ec_Node *p_init_list(Parser *P, ec_Node *type, size_t start_tok) {
    ec_Node *n = p_node(P, EC_NK_INIT_LIST, start_tok);
    size_t mark = p_mark(P);
    n->a = type;
    p_expect(P, EC_TK_LBRACE, NULL);
    while (!p_at(P, EC_TK_RBRACE) && !p_at(P, EC_TK_EOF)) {
        size_t before = P->pos;
        if (p_at(P, EC_TK_DOT) && p_kind(P, 1) == EC_TK_IDENT) {
            ec_Node *d = p_node(P, EC_NK_DESIGNATOR, P->pos);
            p_next(P);
            d->name = p_name(P, p_next(P));
            p_expect(P, EC_TK_ASSIGN, "after field designator");
            d->a = p_expr(P);
            p_finish(P, d);
            p_push(P, d);
        } else {
            p_push(P, p_expr(P));
        }
        if (!p_accept(P, EC_TK_COMMA) || P->pos == before) break;
    }
    n->list = p_list(P, mark);
    p_expect(P, EC_TK_RBRACE, "to close the initializer");
    p_finish(P, n);
    return n;
}

/* ---- macros -------------------------------------------------------------- */

static int name_is(const ec_Name *n, const char *s) {
    return n->n == strlen(s) && memcmp(n->s, s, n->n) == 0;
}

static ec_Node *user_macro_call(Parser *P, ec_Node *n) {
    size_t mark = p_mark(P);
    n->kind = EC_NK_MACRO_CALL;
    if (!p_expect(P, EC_TK_LPAREN, "after macro name")) return n;
    if (!p_at(P, EC_TK_RPAREN)) {
        for (;;) {
            size_t start = P->pos;
            int depth = 0;
            ec_Node *arg;
            for (;;) {
                int k = p_tok(P)->kind;
                if (k == EC_TK_EOF) break;
                if (depth == 0 && (k == EC_TK_COMMA || k == EC_TK_RPAREN)) break;
                if (k == EC_TK_LPAREN || k == EC_TK_LBRACKET || k == EC_TK_LBRACE) depth++;
                else if (k == EC_TK_RPAREN || k == EC_TK_RBRACKET || k == EC_TK_RBRACE) {
                    if (depth == 0) break;
                    depth--;
                }
                p_next(P);
            }
            arg = p_node(P, EC_NK_MACRO_ARG, start);
            arg->lit.toks.first = (uint32_t)start;
            arg->lit.toks.end = (uint32_t)P->pos;
            if (P->pos == start) p_error_unexpected(P, "a macro argument");
            else p_finish(P, arg);
            p_push(P, arg);
            if (!p_accept(P, EC_TK_COMMA)) break;
        }
    }
    n->list = p_list(P, mark);
    p_expect(P, EC_TK_RPAREN, "to close the macro arguments");
    return n;
}

static ec_Node *macro_call(Parser *P) {
    size_t start = P->pos;
    ec_Token *t = p_next(P);
    ec_Name name = p_name(P, t);
    ec_Node *n = p_node(P, EC_NK_MACRO_CALL, start);

    if (name_is(&name, "convert") || name_is(&name, "is")) {
        n->kind = (uint16_t)(name_is(&name, "is") ? EC_NK_IS : EC_NK_CONVERT);
        p_expect(P, EC_TK_LPAREN, "after macro name");
        n->a = p_type(P);
        p_expect(P, EC_TK_COMMA, "after the type");
        n->b = p_expr(P);
    } else if (name_is(&name, "sizeof")) {
        n->kind = EC_NK_SIZEOF;
        p_expect(P, EC_TK_LPAREN, "after macro name");
        n->a = p_type(P);
    } else if (name_is(&name, "typeof") || name_is(&name, "unwrap")) {
        n->kind = (uint16_t)(name_is(&name, "typeof") ? EC_NK_TYPEOF : EC_NK_UNWRAP);
        p_expect(P, EC_TK_LPAREN, "after macro name");
        n->a = p_expr(P);
    } else if (name_is(&name, "assert")) {
        n->kind = EC_NK_ASSERT;
        p_expect(P, EC_TK_LPAREN, "after macro name");
        n->a = p_expr(P);
        if (p_accept(P, EC_TK_COMMA)) n->b = p_expr(P);
    } else if (name_is(&name, "defined")) {
        ec_Token *id;
        n->kind = EC_NK_DEFINED;
        p_expect(P, EC_TK_LPAREN, "after macro name");
        id = p_expect(P, EC_TK_IDENT, "(the name to test)");
        if (id) n->name = p_name(P, id);
    } else if (name_is(&name, "file") || name_is(&name, "line")) {
        n->kind = (uint16_t)(name_is(&name, "file") ? EC_NK_FILE_MACRO : EC_NK_LINE_MACRO);
        p_expect(P, EC_TK_LPAREN, "after macro name");
    } else if (name_is(&name, "require") || name_is(&name, "include")) {
        int is_include = name_is(&name, "include");
        ec_Token *s;
        n->kind = (uint16_t)(is_include ? EC_NK_INCLUDE : EC_NK_REQUIRE);
        if (is_include) {
            p_error_at(P, t, "include! is a declaration and may only appear at the top level");
        } else if (!P->allow_require) {
            p_error_at(P, t, "require! may only initialize a top-level 'let'");
        }
        p_expect(P, EC_TK_LPAREN, "after macro name");
        s = p_expect(P, EC_TK_STRING, "(the module path)");
        if (s) {
            n->lit.str.s = s->v.str.s;
            n->lit.str.n = s->v.str.n;
        }
    } else {
        n->name = name;
        user_macro_call(P, n);
        p_finish(P, n);
        return n;
    }
    p_expect(P, EC_TK_RPAREN, "to close the macro arguments");
    p_finish(P, n);
    return n;
}

/* ---- primary, postfix, unary --------------------------------------------- */

static ec_Node *fn_expr(Parser *P) {
    ec_Node *n = p_node(P, EC_NK_FN_EXPR, P->pos);
    p_next(P); /* fn */
    if (!p_at(P, EC_TK_LPAREN)) n->a = p_type(P);
    n->list = p_params(P, 1);
    P->fn_depth++;
    n->b = p_block(P);
    P->fn_depth--;
    p_finish(P, n);
    return n;
}

static ec_Node *literal(Parser *P, int kind) {
    ec_Token *t = p_tok(P);
    ec_Node *n = p_node(P, kind, P->pos);
    switch (t->kind) {
    case EC_TK_INT: n->lit.i = t->v.i; break;
    case EC_TK_CHAR: n->lit.cp = t->v.cp; break;
    case EC_TK_FLOAT:
    case EC_TK_STRING: n->lit.str.s = t->v.str.s; n->lit.str.n = t->v.str.n; break;
    case EC_TK_KW_TRUE: n->lit.i = 1; break;
    default: break;
    }
    p_next(P);
    return n;
}

static ec_Node *primary(Parser *P) {
    ec_Token *t = p_tok(P);
    size_t start = P->pos;

    if (ec_tk_is_type_kw(t->kind)) {
        ec_Node *type;
        if (p_kind(P, 1) == EC_TK_COLONCOLON) return expr_path(P); /* int::method */
        type = p_type_postfix(P);
        if (!p_at(P, EC_TK_LBRACE)) {
            p_error_unexpected(P, "'{' after the type (a type is not a value)");
            return type;
        }
        return p_init_list(P, type, start);
    }

    switch (t->kind) {
    case EC_TK_INT: return literal(P, EC_NK_INT);
    case EC_TK_FLOAT: return literal(P, EC_NK_FLOAT);
    case EC_TK_CHAR: return literal(P, EC_NK_CHAR);
    case EC_TK_STRING: return literal(P, EC_NK_STRING);
    case EC_TK_KW_TRUE:
    case EC_TK_KW_FALSE: return literal(P, EC_NK_BOOL);
    case EC_TK_KW_NULL: return literal(P, EC_NK_NULL_LIT);
    case EC_TK_KW_SELF: return literal(P, EC_NK_SELF);
    case EC_TK_IDENT: return expr_path(P);
    case EC_TK_COLONCOLON:
        if (p_kind(P, 1) == EC_TK_IDENT) return expr_path(P);
        break;
    case EC_TK_LPAREN: {
        ec_Node *e;
        p_next(P);
        e = p_expr(P);
        p_expect(P, EC_TK_RPAREN, "to close the parenthesized expression");
        if (e) e->flags |= EC_NF_PAREN;
        return e;
    }
    case EC_TK_LBRACE: return p_init_list(P, NULL, start);
    case EC_TK_KW_FN: return fn_expr(P);
    case EC_TK_MACRO: return macro_call(P);
    case EC_TK_ERROR:
        p_error_at(P, t, "invalid token"); /* silent: already reported */
        p_next(P);
        return NULL;
    default: break;
    }
    p_error_unexpected(P, "an expression");
    return NULL;
}

static ec_Node *member(Parser *P, ec_Node *obj, size_t start, uint32_t flags) {
    ec_Node *n = p_node(P, EC_NK_MEMBER, start);
    ec_Token *name;
    p_next(P); /* . ?. -> */
    n->a = obj;
    n->flags |= flags;
    name = p_expect(P, EC_TK_IDENT, "(member name)");
    if (name) n->name = p_name(P, name);
    p_finish(P, n);
    return n;
}

static ec_Node *postfix(Parser *P) {
    size_t start = P->pos;
    ec_Node *e = primary(P);

    while (e) {
        ec_Node *n = NULL;
        switch (p_tok(P)->kind) {
        case EC_TK_LPAREN: {
            size_t mark;
            n = p_node(P, EC_NK_CALL, start);
            p_next(P);
            n->a = e;
            mark = p_mark(P);
            while (!p_at(P, EC_TK_RPAREN) && !p_at(P, EC_TK_EOF)) {
                size_t before = P->pos;
                p_push(P, p_expr(P));
                if (!p_accept(P, EC_TK_COMMA) || P->pos == before) break;
            }
            n->list = p_list(P, mark);
            p_expect(P, EC_TK_RPAREN, "to close the argument list");
            break;
        }
        case EC_TK_LBRACKET:
            if (p_kind(P, 1) == EC_TK_RBRACKET) { /* Point[]{...} */
                if (!type_like(e)) {
                    p_next(P);
                    p_error_unexpected(P, "an index");
                    return e;
                }
                n = p_node(P, EC_NK_TYPE_ARRAY, start);
                n->a = to_type(P, e);
                p_next(P);
                p_next(P);
                p_finish(P, n);
                while (p_at(P, EC_TK_LBRACKET)) {
                    ec_Node *arr = p_node(P, EC_NK_TYPE_ARRAY, start);
                    p_next(P);
                    arr->a = n;
                    if (!p_at(P, EC_TK_RBRACKET)) arr->b = p_expr(P);
                    p_expect(P, EC_TK_RBRACKET, "to close the array type");
                    p_finish(P, arr);
                    n = arr;
                }
                if (!p_at(P, EC_TK_LBRACE)) {
                    p_error_unexpected(P, "'{' after the array type");
                    return n;
                }
                e = p_init_list(P, n, start);
                continue;
            }
            n = p_node(P, EC_NK_INDEX, start);
            p_next(P);
            n->a = e;
            if (!p_at(P, EC_TK_COLON)) n->b = p_expr(P);
            if (p_accept(P, EC_TK_COLON)) {
                n->kind = EC_NK_SLICE;
                if (!p_at(P, EC_TK_RBRACKET)) n->c = p_expr(P);
            }
            p_expect(P, EC_TK_RBRACKET, "to close the index");
            break;
        case EC_TK_DOT: n = member(P, e, start, 0); break;
        case EC_TK_QDOT: n = member(P, e, start, EC_NF_OPTIONAL); break;
        case EC_TK_ARROW:
            p_error_at(P, p_tok(P), "EasyC has no '->'; use '.', which dereferences pointers");
            n = member(P, e, start, 0);
            break;
        case EC_TK_PLUSPLUS:
        case EC_TK_MINUSMINUS:
            n = p_node(P, EC_NK_POSTFIX, start);
            n->op = p_next(P)->kind;
            n->a = e;
            break;
        case EC_TK_LBRACE:
            if (!type_like(e)) return e;
            e = p_init_list(P, to_type(P, e), start);
            continue;
        default: return e;
        }
        p_finish(P, n);
        e = n;
    }
    return e;
}

static ec_Node *new_expr(Parser *P) {
    size_t start = P->pos;
    ec_Node *n = p_node(P, EC_NK_NEW, start);
    ec_Node *t;
    p_next(P); /* new */
    t = p_type_postfix(P);
    if (t && t->kind == EC_NK_TYPE_ARRAY) {
        n->kind = EC_NK_NEW_ARRAY;
        n->a = t->a;
        n->b = t->b;
        if (!t->b) p_error_node(P, t, "'new T[]' needs a length, as in 'new T[n]'");
    } else {
        n->a = t;
        if (p_at(P, EC_TK_LBRACE)) n->b = p_init_list(P, NULL, P->pos);
    }
    p_finish(P, n);
    return n;
}

static ec_Node *unary(Parser *P) {
    size_t start = P->pos;
    ec_Node *n;
    switch (p_tok(P)->kind) {
    case EC_TK_BANG:
    case EC_TK_MINUS:
    case EC_TK_PLUS:
    case EC_TK_TILDE:
    case EC_TK_STAR:
    case EC_TK_AMP:
    case EC_TK_PLUSPLUS:
    case EC_TK_MINUSMINUS: break;
    case EC_TK_KW_NEW: return new_expr(P);
    default: return postfix(P);
    }
    if (!p_enter(P)) return NULL;
    n = p_node(P, EC_NK_UNARY, start);
    n->op = p_next(P)->kind;
    n->a = unary(P);
    p_finish(P, n);
    p_leave(P);
    return n;
}

/* ---- binary and above ---------------------------------------------------- */

static ec_Node *binary(Parser *P, int min_prec) {
    size_t start = P->pos;
    ec_Node *l = unary(P);
    for (;;) {
        int k = p_tok(P)->kind, prec = binary_prec(k);
        ec_Node *n;
        if (!prec || prec < min_prec || !l) return l;
        n = p_node(P, EC_NK_BINARY, start);
        n->op = (uint16_t)k;
        p_next(P);
        n->a = l;
        n->b = binary(P, prec + 1);
        p_finish(P, n);
        l = n;
    }
}

static ec_Node *coalesce(Parser *P) {
    size_t start = P->pos;
    ec_Node *l = binary(P, 1), *n;
    if (!l || !p_at(P, EC_TK_QQ)) return l;
    if (!p_enter(P)) return l;
    n = p_node(P, EC_NK_BINARY, start);
    n->op = p_next(P)->kind;
    n->a = l;
    n->b = coalesce(P); /* right associative */
    p_finish(P, n);
    p_leave(P);
    return n;
}

static ec_Node *ternary(Parser *P) {
    size_t start = P->pos;
    ec_Node *c = coalesce(P), *n;
    if (!c || !p_at(P, EC_TK_QUESTION)) return c;
    n = p_node(P, EC_NK_TERNARY, start);
    p_next(P);
    n->a = c;
    n->b = p_expr(P);
    p_expect(P, EC_TK_COLON, "in conditional expression");
    n->c = p_expr(P);
    p_finish(P, n);
    return n;
}

ec_Node *p_expr(Parser *P) {
    size_t start = P->pos;
    ec_Node *l, *n;
    if (!p_enter(P)) return NULL;
    l = ternary(P);
    if (l && is_assign_op(p_tok(P)->kind)) {
        n = p_node(P, EC_NK_ASSIGN, start);
        n->op = p_next(P)->kind;
        n->a = l;
        n->b = p_expr(P); /* right associative */
        p_finish(P, n);
        l = n;
    }
    p_leave(P);
    return l;
}

ec_Node *p_condition(Parser *P) {
    ec_Node *e;
    p_expect(P, EC_TK_LPAREN, "before the condition");
    e = p_expr(P);
    if (e && e->kind == EC_NK_ASSIGN && !(e->flags & EC_NF_PAREN))
        p_error_node(P, e, "assignment cannot be used directly as a condition; did you mean '=='?");
    p_expect(P, EC_TK_RPAREN, "after the condition");
    return e;
}
