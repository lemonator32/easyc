/*
 * parse_stmt.c - statements (spec 6) and function bodies.
 */
#include "front/parse_internal.h"

/* Skip to a likely statement boundary after an error. Consumes a ';' at the
 * current nesting level, stops before a '}' that closes the enclosing block,
 * and stops before a statement keyword that starts a line. */
static void sync_stmt(Parser *P) {
    int depth = 0;
    for (;;) {
        ec_Token *t = p_tok(P);
        switch (t->kind) {
        case EC_TK_EOF: goto done;
        case EC_TK_LBRACE: depth++; break;
        case EC_TK_RBRACE:
            if (depth == 0) goto done;
            depth--;
            if (depth == 0) {
                p_next(P);
                goto done;
            }
            break;
        case EC_TK_SEMI:
            if (depth == 0) {
                p_next(P);
                goto done;
            }
            break;
        case EC_TK_KW_LET:
        case EC_TK_KW_IF:
        case EC_TK_KW_FOR:
        case EC_TK_KW_WHILE:
        case EC_TK_KW_DO:
        case EC_TK_KW_SWITCH:
        case EC_TK_KW_RETURN:
        case EC_TK_KW_TRY:
        case EC_TK_KW_THROW:
        case EC_TK_KW_DEFER:
            if (depth == 0 && (t->flags & EC_TOKF_LINE_START)) goto done;
            break;
        default: break;
        }
        p_next(P);
    }
done:
    P->panic = 0;
}

/* After a statement that reported an error: if it still ended at a ';' or
 * '}', the parser is already in sync; otherwise skip ahead. */
static void recover_stmt(Parser *P, size_t stmt_start) {
    if (P->pos > stmt_start) {
        int prev = P->toks[P->pos - 1].kind;
        if (prev == EC_TK_SEMI || prev == EC_TK_RBRACE) {
            P->panic = 0;
            return;
        }
    }
    sync_stmt(P);
}

ec_Node *p_block(Parser *P) {
    size_t start = P->pos, mark;
    ec_Node *b = p_node(P, EC_NK_BLOCK, start);
    if (!p_expect(P, EC_TK_LBRACE, NULL)) return b;
    if (!p_enter(P)) return b;
    mark = p_mark(P);
    while (!p_at(P, EC_TK_RBRACE) && !p_at(P, EC_TK_EOF) && !P->oom) {
        size_t before = P->pos;
        ec_Node *s = p_stmt(P);
        if (s) p_push(P, s);
        if (P->panic) recover_stmt(P, before);
        if (P->pos == before) p_next(P); /* always make progress */
    }
    b->list = p_list(P, mark);
    p_expect(P, EC_TK_RBRACE, "to close the block");
    P->panic = 0;
    p_finish(P, b);
    p_leave(P);
    return b;
}

static ec_Node *expect_semi(Parser *P, ec_Node *n, const char *after) {
    p_expect(P, EC_TK_SEMI, after);
    p_finish(P, n);
    return n;
}

static ec_Node *label_target(Parser *P, int kind, int required) {
    ec_Node *n = p_node(P, kind, P->pos);
    p_next(P);
    if (p_at(P, EC_TK_IDENT)) n->name = p_name(P, p_next(P));
    else if (required) p_error_unexpected(P, "a label name");
    return expect_semi(P, n, "after the statement");
}

static ec_Node *if_stmt(Parser *P);

/* if const (cond) { ... } [else { ... } | else if const ...]. Used at the top
 * level (branches hold declarations) and in function bodies (statements). */
ec_Node *p_if_const(Parser *P, ec_NodeList (*branch)(Parser *)) {
    ec_Node *n = p_node(P, EC_NK_IF_CONST, P->pos);
    if (!p_enter(P)) return n;
    p_next(P); /* if */
    p_next(P); /* const */
    n->a = p_condition(P);
    n->list = branch(P);
    if (p_accept(P, EC_TK_KW_ELSE)) {
        if (p_at(P, EC_TK_KW_IF) && p_kind(P, 1) == EC_TK_KW_CONST) {
            size_t mark = p_mark(P);
            p_push(P, p_if_const(P, branch));
            n->list2 = p_list(P, mark);
        } else if (p_at(P, EC_TK_KW_IF)) {
            p_error_at(P, p_tok(P), "an 'if const' chain must continue with 'else if const'");
        } else {
            n->list2 = branch(P);
        }
    }
    p_finish(P, n);
    p_leave(P);
    return n;
}

static ec_NodeList stmt_branch(Parser *P) {
    ec_Node *b = p_block(P);
    return b->list;
}

static ec_Node *if_stmt(Parser *P) {
    ec_Node *n;
    if (p_kind(P, 1) == EC_TK_KW_CONST) return p_if_const(P, stmt_branch);
    n = p_node(P, EC_NK_IF, P->pos);
    p_next(P);
    n->a = p_condition(P);
    n->b = p_stmt(P);
    if (p_accept(P, EC_TK_KW_ELSE)) n->c = p_stmt(P);
    p_finish(P, n);
    return n;
}

static ec_Node *for_stmt(Parser *P) {
    ec_Node *n = p_node(P, EC_NK_FOR, P->pos);
    p_next(P); /* for */
    p_expect(P, EC_TK_LPAREN, "after 'for'");

    if (p_at(P, EC_TK_KW_LET)) {
        ec_Node *decl = p_let(P, 0, 1);
        if (p_accept(P, EC_TK_COLON)) {
            n->kind = EC_NK_FOREACH;
            n->a = decl;
            if (decl->b) p_error_node(P, decl->b, "a for-each variable cannot have an initializer");
            n->b = p_expr(P);
            p_expect(P, EC_TK_RPAREN, "to close the for-each header");
            n->c = p_stmt(P);
            p_finish(P, n);
            return n;
        }
        n->a = decl;
        p_expect(P, EC_TK_SEMI, "after the loop initializer");
    } else if (!p_accept(P, EC_TK_SEMI)) {
        ec_Node *e = p_node(P, EC_NK_EXPR_STMT, P->pos);
        e->a = p_expr(P);
        p_finish(P, e);
        n->a = e;
        p_expect(P, EC_TK_SEMI, "after the loop initializer");
    }
    if (!p_at(P, EC_TK_SEMI)) {
        n->b = p_expr(P);
        if (n->b && n->b->kind == EC_NK_ASSIGN && !(n->b->flags & EC_NF_PAREN))
            p_error_node(P, n->b, "assignment cannot be used directly as a condition; did you mean '=='?");
    }
    p_expect(P, EC_TK_SEMI, "after the loop condition");
    if (!p_at(P, EC_TK_RPAREN)) n->c = p_expr(P);
    p_expect(P, EC_TK_RPAREN, "to close the for header");
    n->d = p_stmt(P);
    p_finish(P, n);
    return n;
}

static ec_Node *switch_stmt(Parser *P) {
    ec_Node *n = p_node(P, EC_NK_SWITCH, P->pos);
    size_t cases;
    p_next(P);
    n->a = p_condition(P);
    if (!p_expect(P, EC_TK_LBRACE, "to open the switch body")) return n;
    cases = p_mark(P);
    while (!p_at(P, EC_TK_RBRACE) && !p_at(P, EC_TK_EOF) && !P->oom) {
        ec_Node *c = p_node(P, EC_NK_CASE, P->pos);
        size_t mark;
        if (p_accept(P, EC_TK_KW_DEFAULT)) {
            /* no values */
        } else if (p_accept(P, EC_TK_KW_CASE)) {
            mark = p_mark(P);
            for (;;) {
                p_push(P, p_expr(P));
                if (!p_accept(P, EC_TK_COMMA)) break;
            }
            c->list = p_list(P, mark);
        } else {
            size_t before = P->pos;
            p_error_unexpected(P, "'case' or 'default'");
            sync_stmt(P);
            if (P->pos == before) p_next(P);
            continue;
        }
        p_expect(P, EC_TK_COLON, "after the case label");
        mark = p_mark(P);
        while (!p_at(P, EC_TK_KW_CASE) && !p_at(P, EC_TK_KW_DEFAULT) && !p_at(P, EC_TK_RBRACE) &&
               !p_at(P, EC_TK_EOF) && !P->oom) {
            size_t before = P->pos;
            ec_Node *s = p_stmt(P);
            if (s) p_push(P, s);
            if (P->panic) recover_stmt(P, before);
            if (P->pos == before) p_next(P);
        }
        c->list2 = p_list(P, mark);
        p_finish(P, c);
        p_push(P, c);
    }
    n->list = p_list(P, cases);
    p_expect(P, EC_TK_RBRACE, "to close the switch body");
    p_finish(P, n);
    return n;
}

static ec_Node *try_stmt(Parser *P) {
    ec_Node *n = p_node(P, EC_NK_TRY, P->pos);
    p_next(P);
    n->a = p_block(P);
    if (p_at(P, EC_TK_KW_CATCH)) {
        ec_Node *c = p_node(P, EC_NK_CATCH, P->pos);
        ec_Token *name;
        p_next(P);
        p_expect(P, EC_TK_LPAREN, "after 'catch'");
        c->a = p_type(P);
        name = p_expect(P, EC_TK_IDENT, "(the caught error's name)");
        if (name) c->name = p_name(P, name);
        p_expect(P, EC_TK_RPAREN, "after the catch binding");
        c->b = p_block(P);
        p_finish(P, c);
        n->b = c;
    }
    if (p_accept(P, EC_TK_KW_FINALLY)) n->c = p_block(P);
    if (!n->b && !n->c) p_error_unexpected(P, "'catch' or 'finally' after the try block");
    p_finish(P, n);
    return n;
}

ec_Node *p_stmt(Parser *P) {
    size_t start = P->pos;
    ec_Node *n;
    ec_Token *t = p_tok(P);

    if (!p_enter(P)) return NULL;
    switch (t->kind) {
    case EC_TK_LBRACE: n = p_block(P); break;
    case EC_TK_SEMI:
        n = p_node(P, EC_NK_EMPTY, start);
        p_next(P);
        break;
    case EC_TK_KW_LET:
        n = p_let(P, 0, 0);
        expect_semi(P, n, "after the declaration");
        break;
    case EC_TK_KW_FN: n = p_fn_decl(P, 0); break;
    case EC_TK_KW_USING: n = p_using(P); break;
    case EC_TK_KW_IF: n = if_stmt(P); break;
    case EC_TK_KW_WHILE:
        n = p_node(P, EC_NK_WHILE, start);
        p_next(P);
        n->a = p_condition(P);
        n->b = p_stmt(P);
        p_finish(P, n);
        break;
    case EC_TK_KW_DO:
        n = p_node(P, EC_NK_DO_WHILE, start);
        p_next(P);
        n->a = p_stmt(P);
        p_expect(P, EC_TK_KW_WHILE, "after the do body");
        n->b = p_condition(P);
        expect_semi(P, n, "after 'do ... while (...)'");
        break;
    case EC_TK_KW_FOR: n = for_stmt(P); break;
    case EC_TK_KW_SWITCH: n = switch_stmt(P); break;
    case EC_TK_KW_BREAK: n = label_target(P, EC_NK_BREAK, 0); break;
    case EC_TK_KW_CONTINUE: n = label_target(P, EC_NK_CONTINUE, 0); break;
    case EC_TK_KW_GOTO: n = label_target(P, EC_NK_GOTO, 1); break;
    case EC_TK_KW_FALLTHROUGH:
        n = p_node(P, EC_NK_FALLTHROUGH, start);
        p_next(P);
        expect_semi(P, n, "after 'fallthrough'");
        break;
    case EC_TK_KW_RETURN:
        n = p_node(P, EC_NK_RETURN, start);
        p_next(P);
        if (!p_at(P, EC_TK_SEMI)) n->a = p_expr(P);
        expect_semi(P, n, "after the return value");
        break;
    case EC_TK_KW_THROW:
        n = p_node(P, EC_NK_THROW, start);
        p_next(P);
        n->a = p_expr(P);
        expect_semi(P, n, "after the thrown value");
        break;
    case EC_TK_KW_DEFER:
        n = p_node(P, EC_NK_DEFER, start);
        p_next(P);
        n->a = p_stmt(P);
        p_finish(P, n);
        break;
    case EC_TK_KW_TRY: n = try_stmt(P); break;
    case EC_TK_KW_ELSE:
        p_error_at(P, t, "'else' without a matching 'if'");
        p_next(P);
        n = NULL;
        break;
    case EC_TK_KW_CASE:
    case EC_TK_KW_DEFAULT:
        p_error_at(P, t, "'%s' outside of a switch", t->kind == EC_TK_KW_CASE ? "case" : "default");
        p_next(P);
        n = NULL;
        break;
    case EC_TK_KW_STRUCT:
    case EC_TK_KW_UNION:
    case EC_TK_KW_ENUM:
    case EC_TK_KW_NAMESPACE:
    case EC_TK_KW_DEFINE:
    case EC_TK_KW_EXPORT:
        p_error_at(P, t, "%s declarations may only appear at the top level of a file",
                   ec_token_desc(t->kind));
        n = NULL;
        break;
    default:
        if (t->kind == EC_TK_IDENT && p_kind(P, 1) == EC_TK_COLON) {
            n = p_node(P, EC_NK_LABELED, start);
            n->name = p_name(P, p_next(P));
            p_next(P); /* : */
            if (p_at(P, EC_TK_RBRACE)) p_error_unexpected(P, "a statement after the label");
            else n->a = p_stmt(P);
            p_finish(P, n);
            break;
        }
        n = p_node(P, EC_NK_EXPR_STMT, start);
        n->a = p_expr(P);
        expect_semi(P, n, "after the expression");
        break;
    }
    p_leave(P);
    return n;
}

/* ---- let and functions -------------------------------------------------- */

ec_Node *p_let(Parser *P, uint32_t flags, int allow_foreach) {
    ec_Node *n = p_node(P, EC_NK_LET, P->pos);
    ec_Token *name;
    int k1;

    p_next(P); /* let */
    n->flags |= flags;
    if (p_accept(P, EC_TK_KW_CONST)) n->flags |= EC_NF_CONST;

    k1 = p_kind(P, 1);
    if (p_at(P, EC_TK_IDENT) &&
        (k1 == EC_TK_ASSIGN || k1 == EC_TK_SEMI || (allow_foreach && k1 == EC_TK_COLON))) {
        name = p_next(P); /* inferred type */
    } else {
        n->a = p_type(P);
        name = p_expect(P, EC_TK_IDENT, "(variable name)");
    }
    if (name) n->name = p_name(P, name);

    if (p_accept(P, EC_TK_ASSIGN)) {
        int saved = P->allow_require;
        P->allow_require = P->fn_depth == 0;
        n->b = p_expr(P);
        P->allow_require = saved;
    } else if (!n->a && name && !P->panic && !(allow_foreach && p_at(P, EC_TK_COLON))) {
        p_error_at(P, name, "'%s' needs a type or an initializer", n->name.s);
    }
    p_finish(P, n);
    return n;
}

/* Parameters: '(' [param (',' param)*] ')'. In an anonymous function a
 * parameter may be just a name (its type is inferred from context). */
ec_NodeList p_params(Parser *P, int anonymous) {
    size_t mark = p_mark(P);
    int index = 0;
    p_expect(P, EC_TK_LPAREN, "to open the parameter list");
    while (!p_at(P, EC_TK_RPAREN) && !p_at(P, EC_TK_EOF) && !P->panic) {
        ec_Node *param = p_node(P, EC_NK_PARAM, P->pos);
        int k1 = p_kind(P, 1);

        /* receivers: self, const self, *self, *const self */
        if (p_at(P, EC_TK_KW_SELF)) {
            param->op = EC_RECV_SELF;
        } else if (p_at(P, EC_TK_KW_CONST) && k1 == EC_TK_KW_SELF) {
            param->op = EC_RECV_CONST_SELF;
        } else if (p_at(P, EC_TK_STAR) && k1 == EC_TK_KW_SELF) {
            param->op = EC_RECV_PTR_SELF;
        } else if (p_at(P, EC_TK_STAR) && k1 == EC_TK_KW_CONST && p_kind(P, 2) == EC_TK_KW_SELF) {
            param->op = EC_RECV_PTR_CONST_SELF;
        }

        if (param->op) {
            while (!p_at(P, EC_TK_KW_SELF)) p_next(P);
            p_next(P);
            if (index != 0) p_error_node(P, param, "'self' must be the first parameter");
        } else if (anonymous && p_at(P, EC_TK_IDENT) &&
                   (k1 == EC_TK_COMMA || k1 == EC_TK_RPAREN)) {
            param->name = p_name(P, p_next(P)); /* type inferred */
        } else {
            ec_Token *name;
            param->a = p_type(P);
            name = p_expect(P, EC_TK_IDENT, "(parameter name)");
            if (name) param->name = p_name(P, name);
            if (p_accept(P, EC_TK_ASSIGN)) param->b = p_expr(P);
        }
        p_finish(P, param);
        p_push(P, param);
        index++;
        if (!p_accept(P, EC_TK_COMMA)) break;
    }
    p_expect(P, EC_TK_RPAREN, "to close the parameter list");
    return p_list(P, mark);
}

/* Turn generic arguments written on a declaration name (max<T>) into
 * GENERIC_PARAM nodes. Each must be a plain name. */
static ec_NodeList generic_params(Parser *P, ec_Node *segment) {
    uint32_t i;
    ec_NodeList l = segment->list;
    for (i = 0; i < l.count; i++) {
        ec_Node *t = l.items[i], *g;
        if (!t || t->kind != EC_NK_TYPE_PATH || t->list.count != 1 || t->list.items[0]->list.count) {
            if (t) p_error_node(P, t, "generic parameters must be plain names");
            continue;
        }
        g = ec_node_new(P->arena, EC_NK_GENERIC_PARAM);
        if (!g) {
            P->oom = 1;
            break;
        }
        g->span = t->span;
        g->name = t->list.items[0]->name;
        l.items[i] = g;
    }
    segment->list.items = NULL;
    segment->list.count = 0;
    return l;
}

ec_Node *p_fn_decl(Parser *P, uint32_t flags) {
    ec_Node *n = p_node(P, EC_NK_FN_DECL, P->pos);
    ec_Node *first, *path = NULL, *last;

    p_next(P); /* fn */
    n->flags |= flags;

    if (p_at(P, EC_TK_LPAREN)) {
        p_error_unexpected(P, "a function name (anonymous functions are expressions)");
        return n;
    }
    first = p_type(P);
    if (p_at(P, EC_TK_LPAREN)) {
        path = first; /* fn name(...): return type inferred */
    } else {
        n->b = first;
        if (p_at(P, EC_TK_IDENT) || ec_tk_is_type_kw(p_tok(P)->kind)) path = p_type_path(P);
        else p_error_unexpected(P, "a function name");
    }
    if (P->panic || P->oom) return n;
    if (!path || path->kind != EC_NK_TYPE_PATH || path->list.count == 0) {
        p_error_node(P, path ? path : n, "expected a function name");
        return n;
    }

    /* a::b::name -> receiver a::b, name, generics from the last segment */
    last = path->list.items[path->list.count - 1];
    if (last->flags & EC_NF_TURBOFISH) p_error_node(P, last, "use 'name<T>' (without '::') to declare generic parameters");
    n->name = last->name;
    n->list2 = generic_params(P, last);
    if (path->list.count > 1) {
        ec_Node *recv = ec_node_new(P->arena, EC_NK_TYPE_PATH);
        if (!recv) {
            P->oom = 1;
            return n;
        }
        recv->span = path->span;
        recv->list.items = path->list.items;
        recv->list.count = path->list.count - 1;
        recv->span.end_line = recv->list.items[recv->list.count - 1]->span.end_line;
        recv->span.end_col = recv->list.items[recv->list.count - 1]->span.end_col;
        n->a = recv;
    }

    n->list = p_params(P, 0);
    if (P->panic) return n;
    P->fn_depth++;
    n->c = p_block(P);
    P->fn_depth--;
    p_finish(P, n);
    return n;
}
