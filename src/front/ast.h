/*
 * ast.h - syntax tree produced by the parser and annotated by the checker.
 *
 * All nodes live in the load-time arena. Fields marked "checker" are filled
 * in during type checking.
 */
#ifndef EC_FRONT_AST_H
#define EC_FRONT_AST_H

#include "front/token.h"

#include <stddef.h>
#include <stdint.h>

typedef struct ec_Type ec_Type;
typedef struct ec_Sym  ec_Sym;
typedef struct ec_Expr ec_Expr;
typedef struct ec_Stmt ec_Stmt;

/* ---- constants (checker) ---------------------------------------------------- */

typedef enum ec_ConstKind { CV_NONE = 0, CV_INT, CV_FLOAT, CV_BOOL, CV_CHAR, CV_STR } ec_ConstKind;

typedef struct ec_Const {
    ec_ConstKind kind;
    uint64_t     bits;   /* CV_INT/CV_BOOL/CV_CHAR: two's complement or unsigned per type */
    int          big;    /* untyped CV_INT whose value is > INT64_MAX (bits is unsigned) */
    double       f;      /* CV_FLOAT */
    const char  *s;      /* CV_STR (not NUL-terminated) */
    size_t       slen;
} ec_Const;

/* ---- types as written --------------------------------------------------------- */

typedef enum ec_ArraySuffix { ARR_NONE = 0, ARR_FIXED, ARR_SLICE, ARR_DYN, ARR_MAP } ec_ArraySuffix;

typedef struct ec_TypeExpr {
    ec_Span        span;
    ec_TokKind     base;       /* TK_KW_INT etc., TK_IDENT (named), or TK_KW_AUTO */
    const char    *name;       /* interned, for TK_IDENT */
    int            is_const;   /* `const T`: the value (or, for pointers and slices, the
                                  pointed-to elements) is read-only */
    int            ptr_depth;
    int            ptr_const;  /* `T *const p`: the pointer itself is read-only */
    ec_Span        ptr_span;
    ec_ArraySuffix array;
    ec_Expr       *array_len;  /* ARR_FIXED */
    struct ec_TypeExpr *map_key; /* ARR_MAP: the key type of `V name[K]` */
    ec_Span        array_span;
    int            is_funcptr; /* typedef R (*Name)(...): this TypeExpr is R */
    struct ec_TypeExpr **fparams; /* is_funcptr: parameter types */
    size_t         nfparams;
    ec_Type       *resolved;   /* checker */
} ec_TypeExpr;

/* ---- expressions ------------------------------------------------------------- */

typedef enum ec_ExprKind {
    E_INT, E_FLOAT, E_CHAR, E_STRING, E_BOOL, E_NULL,
    E_IDENT,
    E_UNARY,      /* op: - + ! ~ & * */
    E_INCDEC,     /* op: TK_INC / TK_DEC; postfix flag */
    E_BINARY,     /* includes && and || */
    E_ASSIGN,     /* op: TK_ASSIGN or a compound assignment */
    E_COND,
    E_CALL,
    E_MEMBER,     /* arrow flag for -> */
    E_INDEX,
    E_SLICE,
    E_CAST,
    E_COMPOUND,   /* T{...} */
    E_INITLIST,   /* {...} where the type comes from context */
    E_SIZEOF,
    E_NEW,
    E_DEFAULT,    /* Type.member: a struct member's default value (immutable) */
    E_CONV        /* implicit conversion inserted by the checker */
} ec_ExprKind;

typedef enum ec_DesigKind { DESIG_NONE = 0, DESIG_FIELD, DESIG_INDEX } ec_DesigKind;

typedef struct ec_InitItem {
    ec_DesigKind desig;
    const char  *field;     /* DESIG_FIELD */
    ec_Expr     *index;     /* DESIG_INDEX */
    ec_Span      desig_span;
    ec_Expr     *value;
    int64_t      slot;      /* checker: resolved field index or element index */
} ec_InitItem;

typedef struct ec_InitList {
    ec_InitItem *items;
    size_t       count;
} ec_InitList;

typedef enum ec_Builtin {
    BI_NONE = 0,
    BI_PRINT, BI_TO_STRING, BI_ASSERT,
    BI_ARRAY_PUSH, BI_ARRAY_POP, BI_ARRAY_INSERT, BI_ARRAY_REMOVE, BI_ARRAY_CLEAR,
    BI_WRAPPING_ADD, BI_WRAPPING_SUB, BI_WRAPPING_MUL,
    BI_FORMAT, BI_COPY, BI_ABS, BI_MIN, BI_MAX, BI_CLAMP,
    BI_SB_APPENDF,
    BI_TO_BYTES, BI_FROM_BYTES, /* docs/SERIALIZATION.md */
    BI_MAP_HAS, BI_MAP_GET, BI_MAP_REMOVE, BI_MAP_CLEAR, /* docs/DEFERRED_FEATURES.md */
    BI_REPL_SHOW,   /* __repl_show(e): "TYPE\nVALUE" (REPL layers only, api/session.c) */
    BI_REPL_TYPEOF, /* __repl_typeof(e): the type name of e, not evaluated (REPL layers only) */
    BI_NATIVE, /* a library function implemented in C (vm/stdlib.c) */
    BI__COUNT
} ec_Builtin;

struct ec_Expr {
    ec_ExprKind kind;
    ec_Span     span;
    ec_Type    *type;   /* checker */
    ec_Const    cv;     /* checker: constant value if cv.kind != CV_NONE */
    int         parens; /* written inside parentheses */
    union {
        struct { uint64_t value; } ilit;
        struct { double value; } flit;
        struct { uint32_t value; } clit;
        struct { const char *s; size_t len; } slit;
        struct { int value; } blit;
        struct { const char *name; ec_Sym *sym; } ident;
        struct { ec_TokKind op; ec_Expr *x; } unary;
        struct { ec_TokKind op; int postfix; ec_Expr *x; } incdec;
        struct { ec_TokKind op; ec_Expr *l, *r; ec_Type *optype; } binary;
        struct { ec_TokKind op; ec_Expr *lhs, *rhs; ec_Type *optype; } assign;
        struct { ec_Expr *c, *a, *b; } cond;
        struct {
            ec_Expr    *callee;
            ec_Expr   **args;
            size_t      nargs;
            int         method;  /* 1 for x.:m(...), 2 for p->:m(...): callee is the member
                                  * x.m / p->m and args[0] is the self pointer &x / p
                                  * (sharing the receiver node x / p with the callee) */
            unsigned    delegates; /* checker: method calls found through [[delegate]]
                                    * members; callee is then x.d1->...->dN->m */
            ec_Builtin  builtin; /* checker */
            int         native;  /* checker: BI_NATIVE / BI_HOST function index */
            ec_Sym     *func;    /* checker: direct call (NULL for calls through pointers) */
            struct ec_Fmt *fmt;  /* checker: parsed print format */
            const char *show;    /* checker: BI_REPL_SHOW value descriptor (vm/show.c) */
        } call;
        struct {
            ec_Expr    *x;
            const char *name;
            ec_Span     name_span;
            int         arrow;
            int         field;  /* checker: field index, or -1 for .len */
        } member;
        struct { ec_Expr *x, *idx; } index;
        struct { ec_Expr *x, *lo, *hi; } slice;
        struct { ec_TypeExpr *te; ec_Expr *x; } cast;
        struct { ec_TypeExpr *te; ec_InitList init; } compound;
        ec_InitList initlist;
        struct { ec_TypeExpr *te; } size_of;
        struct {
            ec_TypeExpr *te;
            ec_Expr     *arena;    /* new(arena) T: NULL for the collector */
            ec_Expr     *count;    /* new T[count] */
            ec_InitList  init;     /* new T{...} */
            int          has_init;
        } new_;
        struct {
            ec_TypeExpr *te;        /* the struct type */
            const char  *name;
            ec_Span      name_span;
            int          field;     /* checker: field index */
            ec_Type     *st;        /* checker: the struct type */
        } def;
        struct { ec_Expr *x; } conv;
    } u;
};

/* ---- statements ------------------------------------------------------------- */

typedef struct ec_VarDecl {
    ec_TypeExpr *te;
    const char  *name;
    ec_Span      name_span;
    ec_Expr     *init;
    int          is_export;
    ec_Sym      *sym;   /* checker */
} ec_VarDecl;

typedef struct ec_SwitchClause {
    ec_Expr  **labels;   /* case expressions */
    size_t     nlabels;
    int        is_default;
    ec_Span    span;     /* first label */
    ec_Stmt  **body;
    size_t     nbody;
} ec_SwitchClause;

typedef enum ec_StmtKind {
    S_EMPTY, S_BLOCK, S_DECLS, S_EXPR, S_IF, S_WHILE, S_DO, S_FOR, S_FOREACH, S_SWITCH,
    S_BREAK, S_CONTINUE, S_FALLTHROUGH, S_RETURN,
    S_DEFER, S_TRY, S_THROW, S_GOTO
} ec_StmtKind;

struct ec_Stmt {
    ec_StmtKind kind;
    ec_Span     span;
    const char *label;      /* `name:` prefix (break/continue target, goto target) */
    ec_Span     label_span;
    /* checker, labeled statements: the braced block the label lives in and
     * how many defers of that block precede it */
    const ec_Stmt *label_block;
    int         label_defers;
    int         has_break;  /* checker: some break targets this statement */
    int         exhaustive; /* checker: switch has a default or covers every enum member */
    union {
        struct { ec_Stmt **items; size_t count; } block;
        struct { ec_VarDecl *items; size_t count; } decls;
        struct { ec_Expr *e; } expr;
        struct { ec_Expr *cond; ec_Stmt *then_s, *else_s; } if_;
        struct { ec_Expr *cond; ec_Stmt *body; } while_; /* S_WHILE and S_DO */
        struct { ec_Stmt *init; ec_Expr *cond; ec_Expr *step; ec_Stmt *body; } for_;
        struct { ec_VarDecl var; ec_Expr *iter; ec_Stmt *body; } foreach;
        struct { ec_Expr *subject; ec_SwitchClause *clauses; size_t nclauses; } switch_;
        /* break/continue/goto; for goto `target` is the labeled statement */
        struct { const char *label; ec_Span label_span; ec_Stmt *target; } jump;
        struct { ec_Expr *value; } ret;
        struct { ec_Stmt *body; } defer;
        struct { ec_Stmt *body; ec_VarDecl var; ec_Stmt *handler; } try_;
        struct { ec_Expr *value; } throw_;
    } u;
};

/* ---- declarations ------------------------------------------------------------ */

typedef struct ec_Param {
    ec_TypeExpr *te;
    const char  *name;
    ec_Span      name_span;
    ec_Sym      *sym; /* checker */
} ec_Param;

typedef struct ec_FieldDecl {
    ec_TypeExpr *te;
    const char  *name;
    ec_Span      name_span;
    int          delegate;      /* [[delegate]]: '.:' / '->:' look up missing methods here */
    ec_Span      delegate_span; /* the attribute, for diagnostics */
    /* Default value (spec 3.8.1): `= expr`, or the body of a member written
     * `R name(params) { ... }`, which the parser turns into a function
     * declaration of its own (`method`, named "Struct.name"). */
    ec_Expr     *init;
    struct ec_Decl *method;
} ec_FieldDecl;

typedef struct ec_EnumItem {
    const char *name;
    ec_Span     name_span;
    ec_Expr    *value; /* may be NULL */
    ec_Sym     *sym;   /* checker */
} ec_EnumItem;

/* D_STMT: a statement at the top level of a file (top-level code). It runs
 * in the file's initializer, in textual order with the global variables'
 * initializers (spec 5). */
typedef enum ec_DeclKind { D_FUNC, D_VAR, D_STRUCT, D_ENUM, D_TYPEDEF, D_IMPORT, D_STMT } ec_DeclKind;

typedef struct ec_Decl {
    ec_DeclKind kind;
    ec_Span     span;
    const char *file;       /* source the declaration was parsed from */
    int         is_export;
    /* Declarations provided by the host application (api/embed.c):
     * host_index is the ec_register_type index of a host type, the
     * ec_register_native index of a native function, or -1. */
    int         is_host;
    int32_t     host_index;
    int         unit;       /* index of the file in the load (api/load.c); -1 for host
                               declarations */
    const char *name;
    ec_Span     name_span;
    union {
        struct {
            ec_TypeExpr *ret;
            ec_Param    *params;
            size_t       nparams;
            ec_Stmt     *body;
            /* A struct member's body (ec_FieldDecl.method): not a name in
             * scope; reached as Struct.member. */
            const struct ec_Decl *owner;
        } func;
        ec_VarDecl var;
        struct {
            ec_FieldDecl *fields;
            size_t        nfields;
            int           opaque; /* host handle type: no fields, used only as `T *` */
        } struct_;
        struct { ec_EnumItem *items; size_t nitems; } enum_;
        struct { ec_TypeExpr *te; } typedef_;
        struct { const char *path; size_t len; } import;
        ec_Stmt *stmt; /* D_STMT */
    } u;
    ec_Sym *sym; /* checker */
} ec_Decl;

typedef struct ec_Ast {
    const char *file;
    ec_Decl   **decls;
    size_t      ndecls;
    /* Modules (api/load.c): the files this one imports, and whether it was
     * compiled by an earlier load (then it is checked for its declarations
     * but not compiled again; `module` is its ec_Module). */
    struct ec_Ast **imports;
    size_t          nimports;
    int             reused;
    void           *module;
    /* A REPL layer (api/session.c): every declaration is exported, and of
     * the names its imports export, the last import's win (later layers
     * shadow earlier ones) instead of being ambiguous. */
    int             layered;
} ec_Ast;

#endif /* EC_FRONT_AST_H */
