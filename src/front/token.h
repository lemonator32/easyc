/*
 * token.h - token kinds and the token record.
 */
#ifndef EC_FRONT_TOKEN_H
#define EC_FRONT_TOKEN_H

#include <stddef.h>
#include <stdint.h>

/* X(name, spelling) */
#define EC_TOKENS(X)                                                                     \
    X(EOF, "end of file") X(ERROR, "invalid token")                                      \
    X(IDENT, "identifier") X(INT, "integer literal") X(FLOAT, "floating-point literal")  \
    X(CHAR, "character literal") X(STRING, "string literal")                             \
    /* punctuation */                                                                    \
    X(LBRACE, "{") X(RBRACE, "}") X(LPAREN, "(") X(RPAREN, ")") X(LBRACKET, "[")         \
    X(RBRACKET, "]") X(SEMI, ";") X(COMMA, ",") X(DOT, ".") X(DOTDOT, "..")              \
    X(ELLIPSIS, "...") X(ARROW, "->") X(DOT_COLON, ".:") X(ARROW_COLON, "->:") X(COLON, ":") X(QUESTION, "?") X(PLUS, "+")        \
    X(MINUS, "-") X(STAR, "*") X(SLASH, "/") X(PERCENT, "%") X(INC, "++") X(DEC, "--")   \
    X(AMP, "&") X(PIPE, "|") X(CARET, "^") X(TILDE, "~") X(BANG, "!") X(ANDAND, "&&")    \
    X(OROR, "||") X(SHL, "<<") X(SHR, ">>") X(EQ, "==") X(NE, "!=") X(LT, "<")           \
    X(GT, ">") X(LE, "<=") X(GE, ">=") X(ASSIGN, "=") X(PLUS_ASSIGN, "+=")               \
    X(MINUS_ASSIGN, "-=") X(STAR_ASSIGN, "*=") X(SLASH_ASSIGN, "/=")                     \
    X(PERCENT_ASSIGN, "%=") X(AMP_ASSIGN, "&=") X(PIPE_ASSIGN, "|=")                     \
    X(CARET_ASSIGN, "^=") X(SHL_ASSIGN, "<<=") X(SHR_ASSIGN, ">>=")                      \
    /* keywords */                                                                       \
    X(KW_TYPEDEF, "typedef") X(KW_STRUCT, "struct") X(KW_ENUM, "enum")                   \
    X(KW_CONST, "const") X(KW_IF, "if") X(KW_ELSE, "else") X(KW_FOR, "for")              \
    X(KW_WHILE, "while") X(KW_DO, "do") X(KW_SWITCH, "switch") X(KW_CASE, "case")        \
    X(KW_DEFAULT, "default") X(KW_BREAK, "break") X(KW_CONTINUE, "continue")             \
    X(KW_FALLTHROUGH, "fallthrough") X(KW_RETURN, "return") X(KW_GOTO, "goto")           \
    X(KW_TRY, "try") X(KW_CATCH, "catch") X(KW_THROW, "throw") X(KW_DEFER, "defer")      \
    X(KW_NEW, "new") X(KW_IMPORT, "import") X(KW_EXPORT, "export") X(KW_NULL, "NULL")    \
    X(KW_TRUE, "true") X(KW_FALSE, "false") X(KW_AUTO, "auto") X(KW_SIZEOF, "sizeof")    \
    /* built-in type names */                                                            \
    X(KW_VOID, "void") X(KW_BOOL, "bool") X(KW_STRING, "string") X(KW_CHAR_T, "char")    \
    X(KW_INT8, "int8") X(KW_INT16, "int16") X(KW_INT32, "int32") X(KW_INT64, "int64")    \
    X(KW_UINT8, "uint8") X(KW_UINT16, "uint16") X(KW_UINT32, "uint32")                   \
    X(KW_UINT64, "uint64") X(KW_INT, "int") X(KW_UINT, "uint") X(KW_LONG, "long")        \
    X(KW_ULONG, "ulong") X(KW_BYTE, "byte") X(KW_FLOAT, "float") X(KW_DOUBLE, "double")

typedef enum ec_TokKind {
#define X(name, s) TK_##name,
    EC_TOKENS(X)
#undef X
    TK__COUNT
} ec_TokKind;

#define TK_FIRST_KEYWORD TK_KW_TYPEDEF
#define TK_FIRST_TYPE_KW TK_KW_VOID
#define TK_LAST_TYPE_KW  TK_KW_DOUBLE

typedef struct ec_Pos {
    uint32_t line, col; /* 1-based; col counts code points */
} ec_Pos;

typedef struct ec_Span {
    ec_Pos start, end; /* end is exclusive */
} ec_Span;

typedef struct ec_Token {
    ec_TokKind  kind;
    const char *text; /* points into the source */
    size_t      len;
    ec_Span     span;
    int         space_before; /* whitespace/comment precedes the token */
} ec_Token;

const char *ec_tok_spelling(ec_TokKind k);

#endif /* EC_FRONT_TOKEN_H */
