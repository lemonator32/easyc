/*
 * ast.h - syntax tree produced by the parser.
 *
 * Every node has the same shape; what each child slot means depends on the
 * kind and is listed in EC_NODE_LIST below as (a, b, c, d, list, list2)
 * labels. A NULL label means the slot is unused. The dumper is driven by
 * the same table, so it stays in sync with the node definitions.
 *
 * Nodes live in the module's arena and are never freed individually.
 */
#ifndef EC_FRONT_AST_H
#define EC_FRONT_AST_H

#include "core/arena.h"
#include "easyc.h"
#include "front/token.h"

#include <stddef.h>
#include <stdint.h>

#define N_ NULL

/* X(kind, "Name", a, b, c, d, list, list2) */
#define EC_NODE_LIST(X)                                                              \
    /* ---- types ---- */                                                            \
    X(TYPE_BUILTIN, "TypeBuiltin", N_, N_, N_, N_, N_, N_) /* op = keyword token */ \
    X(TYPE_PATH, "TypePath", N_, N_, N_, N_, "", N_)       /* list = Segment */     \
    X(TYPE_PTR, "TypePtr", "", N_, N_, N_, N_, N_)                                   \
    X(TYPE_CONST, "TypeConst", "", N_, N_, N_, N_, N_)                               \
    X(TYPE_NULLABLE, "TypeNullable", "", N_, N_, N_, N_, N_)                         \
    X(TYPE_ARRAY, "TypeArray", "elem", "size", N_, N_, N_, N_) /* size NULL: slice */ \
    X(TYPE_FN, "TypeFn", "ret", N_, N_, N_, "params", N_)                            \
    X(TYPE_STRUCT, "TypeStruct", N_, N_, N_, N_, "", N_) /* anonymous */             \
    X(TYPE_UNION, "TypeUnion", N_, N_, N_, N_, "", N_)   /* anonymous */             \
    X(SEGMENT, "Segment", N_, N_, N_, N_, "args", N_)    /* name; generic args */    \
    /* ---- expressions ---- */                                                      \
    X(INT, "Int", N_, N_, N_, N_, N_, N_)                                            \
    X(FLOAT, "Float", N_, N_, N_, N_, N_, N_)                                        \
    X(CHAR, "Char", N_, N_, N_, N_, N_, N_)                                          \
    X(STRING, "String", N_, N_, N_, N_, N_, N_)                                      \
    X(BOOL, "Bool", N_, N_, N_, N_, N_, N_)                                          \
    X(NULL_LIT, "Null", N_, N_, N_, N_, N_, N_)                                      \
    X(SELF, "Self", N_, N_, N_, N_, N_, N_)                                          \
    X(PATH, "Path", N_, N_, N_, N_, "", N_) /* list = Segment */                     \
    X(UNARY, "Unary", "", N_, N_, N_, N_, N_)                                        \
    X(POSTFIX, "Postfix", "", N_, N_, N_, N_, N_)                                    \
    X(BINARY, "Binary", "", "", N_, N_, N_, N_)                                      \
    X(ASSIGN, "Assign", "", "", N_, N_, N_, N_)                                      \
    X(TERNARY, "Ternary", "cond", "then", "else", N_, N_, N_)                        \
    X(CALL, "Call", "callee", N_, N_, N_, "args", N_)                                \
    X(INDEX, "Index", "", "index", N_, N_, N_, N_)                                   \
    X(SLICE, "Slice", "", "lo", "hi", N_, N_, N_)                                    \
    X(MEMBER, "Member", "", N_, N_, N_, N_, N_) /* name */                           \
    X(NEW, "New", "type", "init", N_, N_, N_, N_)                                    \
    X(NEW_ARRAY, "NewArray", "elem", "count", N_, N_, N_, N_)                        \
    X(INIT_LIST, "InitList", "type", N_, N_, N_, "", N_)                             \
    X(DESIGNATOR, "Designator", "", N_, N_, N_, N_, N_) /* .name = a */              \
    X(FN_EXPR, "FnExpr", "ret", "body", N_, N_, "params", N_)                        \
    X(MACRO_CALL, "MacroCall", N_, N_, N_, N_, "", N_) /* name; list = MacroArg */   \
    X(MACRO_ARG, "MacroArg", N_, N_, N_, N_, N_, N_)   /* lit.toks */                \
    X(CONVERT, "Convert", "type", "value", N_, N_, N_, N_)                           \
    X(IS, "Is", "type", "value", N_, N_, N_, N_)                                     \
    X(SIZEOF, "Sizeof", "type", N_, N_, N_, N_, N_)                                  \
    X(TYPEOF, "Typeof", "", N_, N_, N_, N_, N_)                                      \
    X(DEFINED, "Defined", N_, N_, N_, N_, N_, N_) /* name */                         \
    X(ASSERT, "Assert", "cond", "message", N_, N_, N_, N_)                           \
    X(UNWRAP, "Unwrap", "", N_, N_, N_, N_, N_)                                      \
    X(FILE_MACRO, "File", N_, N_, N_, N_, N_, N_)                                    \
    X(LINE_MACRO, "Line", N_, N_, N_, N_, N_, N_)                                    \
    X(REQUIRE, "Require", N_, N_, N_, N_, N_, N_) /* lit.str = path */               \
    /* ---- statements ---- */                                                       \
    X(BLOCK, "Block", N_, N_, N_, N_, "", N_)                                        \
    X(EMPTY, "Empty", N_, N_, N_, N_, N_, N_)                                        \
    X(EXPR_STMT, "ExprStmt", "", N_, N_, N_, N_, N_)                                 \
    X(IF, "If", "cond", "then", "else", N_, N_, N_)                                  \
    X(IF_CONST, "IfConst", "cond", N_, N_, N_, "then", "else")                       \
    X(WHILE, "While", "cond", "body", N_, N_, N_, N_)                                \
    X(DO_WHILE, "DoWhile", "body", "cond", N_, N_, N_, N_)                           \
    X(FOR, "For", "init", "cond", "step", "body", N_, N_)                            \
    X(FOREACH, "ForEach", "var", "iter", "body", N_, N_, N_)                         \
    X(SWITCH, "Switch", "subject", N_, N_, N_, "", N_)                               \
    X(CASE, "Case", N_, N_, N_, N_, "values", "body") /* no values: default */       \
    X(BREAK, "Break", N_, N_, N_, N_, N_, N_)       /* name = label */               \
    X(CONTINUE, "Continue", N_, N_, N_, N_, N_, N_) /* name = label */               \
    X(FALLTHROUGH, "Fallthrough", N_, N_, N_, N_, N_, N_)                            \
    X(RETURN, "Return", "", N_, N_, N_, N_, N_)                                      \
    X(GOTO, "Goto", N_, N_, N_, N_, N_, N_) /* name = label */                       \
    X(LABELED, "Labeled", "", N_, N_, N_, N_, N_)                                    \
    X(TRY, "Try", "body", "catch", "finally", N_, N_, N_)                            \
    X(CATCH, "Catch", "type", "body", N_, N_, N_, N_) /* name = binding */           \
    X(THROW, "Throw", "", N_, N_, N_, N_, N_)                                        \
    X(DEFER, "Defer", "", N_, N_, N_, N_, N_)                                        \
    /* ---- declarations ---- */                                                     \
    X(MODULE, "Module", N_, N_, N_, N_, "", N_)                                      \
    X(LET, "Let", "type", "init", N_, N_, N_, N_)                                    \
    X(FN_DECL, "FnDecl", "receiver", "ret", "body", N_, "params", "generics")        \
    X(PARAM, "Param", "type", "default", N_, N_, N_, N_) /* op = EC_RECV_* */        \
    X(GENERIC_PARAM, "GenericParam", N_, N_, N_, N_, N_, N_)                         \
    X(STRUCT, "Struct", N_, N_, N_, N_, "fields", "generics")                        \
    X(UNION, "Union", N_, N_, N_, N_, "fields", "generics")                          \
    X(FIELD, "Field", "type", N_, N_, N_, N_, N_)                                    \
    X(ENUM, "Enum", N_, N_, N_, N_, "", N_)                                          \
    X(ENUM_MEMBER, "EnumMember", "value", N_, N_, N_, N_, N_)                        \
    X(NAMESPACE, "Namespace", "path", N_, N_, N_, "", N_)                            \
    X(USING, "Using", "path", N_, N_, N_, N_, N_) /* op = EC_USING_*; name = alias */ \
    X(DEFINE, "Define", N_, N_, N_, N_, "params", N_) /* lit.toks = body */          \
    X(MACRO_PARAM, "MacroParam", N_, N_, N_, N_, N_, N_) /* op = EC_MPARAM_* */      \
    X(INCLUDE, "Include", N_, N_, N_, N_, N_, N_) /* lit.str = path */

typedef enum ec_NodeKind {
#define EC_NK_ENUM(k, name, a, b, c, d, l, l2) EC_NK_##k,
    EC_NODE_LIST(EC_NK_ENUM)
#undef EC_NK_ENUM
    EC_NK__COUNT
} ec_NodeKind;

/* Node flags */
#define EC_NF_EXPORT    0x01u /* declaration marked export */
#define EC_NF_CONST     0x02u /* let const */
#define EC_NF_OPTIONAL  0x04u /* ?. member access */
#define EC_NF_LEADING   0x08u /* path starts with '::' (enum shorthand) */
#define EC_NF_PAREN     0x10u /* expression was parenthesized */
#define EC_NF_TURBOFISH 0x20u /* segment args written as ::<...> */

/* PARAM receivers (op) */
enum { EC_RECV_NONE, EC_RECV_SELF, EC_RECV_CONST_SELF, EC_RECV_PTR_SELF, EC_RECV_PTR_CONST_SELF };

/* USING forms (op) */
enum { EC_USING_NAME, EC_USING_NAMESPACE, EC_USING_ENUM, EC_USING_STRUCT, EC_USING_ALIAS };

/* MACRO_PARAM kinds (op) */
enum { EC_MPARAM_EXPR, EC_MPARAM_TYPE, EC_MPARAM_IDENT, EC_MPARAM_BLOCK };

typedef struct ec_Node ec_Node;

typedef struct ec_NodeList {
    ec_Node **items;
    uint32_t  count;
} ec_NodeList;

typedef struct ec_Name {
    const char *s; /* NUL-terminated, in the arena; NULL if absent */
    uint32_t    n;
} ec_Name;

struct ec_Node {
    uint16_t    kind; /* ec_NodeKind */
    uint16_t    op;   /* operator token kind, or a kind-specific enum */
    uint32_t    flags;
    ec_Span     span;
    ec_Name     name;
    ec_Node    *a, *b, *c, *d;
    ec_NodeList list, list2;
    union {
        uint64_t i;  /* INT; BOOL (0/1) */
        uint32_t cp; /* CHAR */
        struct {     /* STRING, FLOAT (text), REQUIRE, INCLUDE */
            const char *s;
            size_t      n;
        } str;
        struct { /* MACRO_ARG, DEFINE: token index range [first, end) */
            uint32_t first, end;
        } toks;
    } lit;
};

ec_Node    *ec_node_new(ec_Arena *ar, int kind);
const char *ec_node_kind_name(int kind);

/* Write an indented, human-readable tree. tokens/src (optional) let macro
 * arguments and bodies show their source text. The format is a debugging
 * aid and is not stable. */
void ec_ast_dump(const ec_Node *root, const ec_Token *tokens, const char *src, int spans,
                 ec_WriteFn out, void *ud);

#endif /* EC_FRONT_AST_H */
