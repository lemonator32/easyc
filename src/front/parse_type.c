/*
 * parse_type.c - type grammar (spec 3.2).
 *
 *   type      := unary ('?')*
 *   unary     := '*' unary | 'const' unary | postfix
 *   postfix   := primary ('[' expr? ']')*
 *   primary   := builtin | path | '(' type ')' | fn-type | struct/union '{' fields '}'
 *
 * So '[]' binds tightest, then prefix '*' / 'const', then '?':
 * '*int[]' is a pointer to a slice and '*int?' is a nullable pointer.
 */
#include "front/parse_internal.h"

ec_Node *p_generic_args(Parser *P, ec_Node *segment) {
    size_t mark = p_mark(P);
    if (!p_at(P, EC_TK_GT) && !p_at(P, EC_TK_SHR)) {
        for (;;) {
            p_push(P, p_type(P));
            if (!p_accept(P, EC_TK_COMMA)) break;
        }
    }
    p_expect_gt(P);
    segment->list = p_list(P, mark);
    p_finish(P, segment);
    return segment;
}

ec_Node *p_type_path(Parser *P) {
    size_t start = P->pos, mark = p_mark(P);
    ec_Node *path = p_node(P, EC_NK_TYPE_PATH, start);
    int first = 1;

    for (;;) {
        ec_Token *t = p_tok(P);
        ec_Node *seg;
        if (!(t->kind == EC_TK_IDENT || (first && ec_tk_is_type_kw(t->kind)))) {
            p_error_unexpected(P, "a name");
            break;
        }
        seg = p_node(P, EC_NK_SEGMENT, P->pos);
        seg->name = p_name(P, p_next(P));
        if (p_accept(P, EC_TK_LT)) {
            p_generic_args(P, seg);
        } else if (p_at(P, EC_TK_COLONCOLON) && p_kind(P, 1) == EC_TK_LT) {
            p_next(P);
            p_next(P);
            seg->flags |= EC_NF_TURBOFISH;
            p_generic_args(P, seg);
        }
        p_push(P, seg);
        first = 0;
        if (p_at(P, EC_TK_COLONCOLON) && p_kind(P, 1) == EC_TK_IDENT) {
            p_next(P);
            continue;
        }
        break;
    }
    path->list = p_list(P, mark);
    p_finish(P, path);
    return path;
}

ec_NodeList p_fields(Parser *P) {
    size_t mark = p_mark(P);
    p_expect(P, EC_TK_LBRACE, NULL);
    while (!p_at(P, EC_TK_RBRACE) && !p_at(P, EC_TK_EOF)) {
        size_t before = P->pos;
        ec_Node *f = p_node(P, EC_NK_FIELD, P->pos);
        ec_Token *name;
        f->a = p_type(P);
        name = p_expect(P, EC_TK_IDENT, "(field name)");
        if (name) f->name = p_name(P, name);
        if (p_at(P, EC_TK_COMMA)) {
            p_error_at(P, p_tok(P), "declare one field per line: 'type name;'");
        }
        p_expect(P, EC_TK_SEMI, "after field");
        p_finish(P, f);
        p_push(P, f);
        if (P->panic) { /* resynchronize at the next ';' or '}' */
            while (!p_at(P, EC_TK_SEMI) && !p_at(P, EC_TK_RBRACE) && !p_at(P, EC_TK_EOF))
                p_next(P);
            p_accept(P, EC_TK_SEMI);
            P->panic = 0;
        }
        if (P->pos == before) p_next(P);
    }
    p_expect(P, EC_TK_RBRACE, "to close the field list");
    return p_list(P, mark);
}

static ec_Node *fn_type(Parser *P) {
    size_t start = P->pos, mark;
    ec_Node *n = p_node(P, EC_NK_TYPE_FN, start);
    p_next(P); /* fn */
    if (!p_at(P, EC_TK_LPAREN)) n->a = p_type(P);
    p_expect(P, EC_TK_LPAREN, "in function type");
    mark = p_mark(P);
    while (!p_at(P, EC_TK_RPAREN) && !p_at(P, EC_TK_EOF)) {
        ec_Node *param = p_node(P, EC_NK_PARAM, P->pos);
        param->a = p_type(P);
        if (p_at(P, EC_TK_IDENT)) param->name = p_name(P, p_next(P));
        p_finish(P, param);
        p_push(P, param);
        if (!p_accept(P, EC_TK_COMMA)) break;
    }
    n->list = p_list(P, mark);
    p_expect(P, EC_TK_RPAREN, "to close the parameter types");
    p_finish(P, n);
    return n;
}

static ec_Node *type_primary(Parser *P) {
    ec_Token *t = p_tok(P);
    size_t start = P->pos;

    if (ec_tk_is_type_kw(t->kind)) {
        ec_Node *n;
        if (p_kind(P, 1) == EC_TK_COLONCOLON) return p_type_path(P); /* int::method */
        n = p_node(P, EC_NK_TYPE_BUILTIN, start);
        n->op = t->kind;
        p_next(P);
        return n;
    }
    switch (t->kind) {
    case EC_TK_IDENT: return p_type_path(P);
    case EC_TK_LPAREN: {
        ec_Node *inner;
        p_next(P);
        inner = p_type(P);
        p_expect(P, EC_TK_RPAREN, "to close the parenthesized type");
        return inner;
    }
    case EC_TK_KW_FN: return fn_type(P);
    case EC_TK_KW_STRUCT:
    case EC_TK_KW_UNION:
        if (p_kind(P, 1) == EC_TK_LBRACE) {
            ec_Node *n = p_node(P, t->kind == EC_TK_KW_STRUCT ? EC_NK_TYPE_STRUCT : EC_NK_TYPE_UNION,
                                start);
            p_next(P);
            n->list = p_fields(P);
            p_finish(P, n);
            return n;
        }
        p_error_at(P, t, "named struct and union types must be declared at the top level");
        return NULL;
    default: p_error_unexpected(P, "a type"); return NULL;
    }
}

ec_Node *p_type_postfix(Parser *P) {
    size_t start = P->pos;
    ec_Node *t = type_primary(P);
    while (t && p_at(P, EC_TK_LBRACKET)) {
        ec_Node *arr = p_node(P, EC_NK_TYPE_ARRAY, start);
        p_next(P);
        arr->a = t;
        if (!p_at(P, EC_TK_RBRACKET)) arr->b = p_expr(P);
        p_expect(P, EC_TK_RBRACKET, "to close the array type");
        p_finish(P, arr);
        t = arr;
    }
    return t;
}

static ec_Node *type_unary(Parser *P) {
    size_t start = P->pos;
    ec_Node *n;
    int kind;
    if (p_at(P, EC_TK_STAR)) kind = EC_NK_TYPE_PTR;
    else if (p_at(P, EC_TK_KW_CONST)) kind = EC_NK_TYPE_CONST;
    else return p_type_postfix(P);

    if (!p_enter(P)) return NULL;
    n = p_node(P, kind, start);
    p_next(P);
    n->a = type_unary(P);
    p_finish(P, n);
    p_leave(P);
    return n;
}

ec_Node *p_type(Parser *P) {
    size_t start = P->pos;
    ec_Node *t;
    if (!p_enter(P)) return NULL;
    t = type_unary(P);
    while (t && (p_at(P, EC_TK_QUESTION) || p_at(P, EC_TK_QQ))) {
        ec_Node *n = p_node(P, EC_NK_TYPE_NULLABLE, start);
        if (p_at(P, EC_TK_QQ)) p_error_at(P, p_tok(P), "a type can only be made nullable once");
        p_next(P);
        n->a = t;
        p_finish(P, n);
        t = n;
    }
    p_leave(P);
    return t;
}
