/*
 * parse_internal.h - state and helpers shared by the parser source files.
 */
#ifndef EC_FRONT_PARSE_INTERNAL_H
#define EC_FRONT_PARSE_INTERNAL_H

#include "front/parser.h"

typedef struct Parser {
    ec_Alloc    *A;
    ec_Arena    *arena;
    ec_DiagList *diags;
    const char  *file;
    const char  *src;
    ec_Token    *toks;
    size_t       ntoks;
    size_t       pos;

    int panic;      /* suppress errors until the next synchronization point */
    int oom;
    int incomplete; /* an error was reported at end of input */
    int depth;      /* current nesting, bounded by EC_MAX_NESTING */
    int fn_depth;   /* > 0 inside a function body */
    int allow_require; /* parsing the initializer of a top-level let */

    /* LIFO scratch stack for building node lists */
    ec_Node **scratch;
    size_t    scratch_len, scratch_cap;

    /* Returned by p_node when the arena is exhausted, so callers never see
     * NULL; P->oom makes sure the result is discarded. */
    ec_Node oom_node;
} Parser;

/* ---- tokens ---- */
ec_Token *p_tok(Parser *P);              /* current token */
int       p_kind(Parser *P, size_t ahead); /* kind of a lookahead token */
int       p_at(Parser *P, int kind);
ec_Token *p_next(Parser *P);             /* consume and return the current token */
int       p_accept(Parser *P, int kind);
ec_Token *p_expect(Parser *P, int kind, const char *context);
int       p_expect_gt(Parser *P);        /* '>' closing generic args; splits '>>' */

/* ---- diagnostics ---- */
void p_error_at(Parser *P, const ec_Token *t, const char *fmt, ...) EC_PRINTF_LIKE(3, 4);
void p_error_node(Parser *P, const ec_Node *n, const char *fmt, ...) EC_PRINTF_LIKE(3, 4);
void p_error_unexpected(Parser *P, const char *expected);

/* ---- nesting guard: returns 0 (after reporting) when too deep ---- */
int  p_enter(Parser *P);
void p_leave(Parser *P);

/* ---- nodes ---- */
ec_Node    *p_node(Parser *P, int kind, size_t start_tok); /* span starts at start_tok */
void        p_finish(Parser *P, ec_Node *n);               /* span ends at the previous token */
ec_Name     p_name(Parser *P, const ec_Token *t);          /* identifier text (MACRO: without '!') */
size_t      p_mark(Parser *P);
void        p_push(Parser *P, ec_Node *n);
ec_NodeList p_list(Parser *P, size_t mark);

/* ---- grammar ---- */
ec_Node *p_type(Parser *P);         /* full type, including trailing '?' */
ec_Node *p_type_postfix(Parser *P); /* primary type plus '[...]' suffixes */
ec_Node *p_type_path(Parser *P);    /* a::b<T>::c */
ec_Node *p_generic_args(Parser *P, ec_Node *segment); /* after '<' */
ec_NodeList p_fields(Parser *P);    /* '{' (type name ';')* '}' */

ec_Node *p_expr(Parser *P);
ec_Node *p_init_list(Parser *P, ec_Node *type, size_t start_tok);
ec_Node *p_condition(Parser *P); /* '(' expr ')' with the assignment check */

ec_Node    *p_block(Parser *P);
ec_Node    *p_stmt(Parser *P);
ec_Node    *p_let(Parser *P, uint32_t flags, int allow_foreach);
ec_Node    *p_fn_decl(Parser *P, uint32_t flags);
ec_NodeList p_params(Parser *P, int anonymous);
ec_Node    *p_if_const(Parser *P, ec_NodeList (*branch)(Parser *));
ec_Node    *p_using(Parser *P);

#endif /* EC_FRONT_PARSE_INTERNAL_H */
