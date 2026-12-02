/*
 * token.h - token kinds and the token record produced by the lexer.
 */
#ifndef EC_FRONT_TOKEN_H
#define EC_FRONT_TOKEN_H

#include <stddef.h>
#include <stdint.h>

/* X(name, description). Order matters: keyword and type-keyword ranges are
 * checked with EC_TK_FIRST_* / EC_TK_LAST_* below. */
#define EC_TOKEN_LIST(X)                       \
    X(EOF, "end of input")                     \
    X(ERROR, "invalid token")                  \
    X(IDENT, "identifier")                     \
    X(MACRO, "macro name")                     \
    X(INT, "integer literal")                  \
    X(FLOAT, "float literal")                  \
    X(CHAR, "character literal")               \
    X(STRING, "string literal")                \
    /* punctuation */                          \
    X(LPAREN, "'('")                           \
    X(RPAREN, "')'")                           \
    X(LBRACE, "'{'")                           \
    X(RBRACE, "'}'")                           \
    X(LBRACKET, "'['")                         \
    X(RBRACKET, "']'")                         \
    X(SEMI, "';'")                             \
    X(COMMA, "','")                            \
    X(DOT, "'.'")                              \
    X(COLON, "':'")                            \
    X(COLONCOLON, "'::'")                      \
    X(QUESTION, "'?'")                         \
    X(QQ, "'?\?'")                             \
    X(QDOT, "'?.'")                            \
    X(PLUS, "'+'")                             \
    X(MINUS, "'-'")                            \
    X(STAR, "'*'")                             \
    X(SLASH, "'/'")                            \
    X(PERCENT, "'%'")                          \
    X(AMP, "'&'")                              \
    X(PIPE, "'|'")                             \
    X(CARET, "'^'")                            \
    X(TILDE, "'~'")                            \
    X(BANG, "'!'")                             \
    X(ASSIGN, "'='")                           \
    X(LT, "'<'")                               \
    X(GT, "'>'")                               \
    X(PLUSPLUS, "'++'")                        \
    X(MINUSMINUS, "'--'")                      \
    X(PLUS_ASSIGN, "'+='")                     \
    X(MINUS_ASSIGN, "'-='")                    \
    X(STAR_ASSIGN, "'*='")                     \
    X(SLASH_ASSIGN, "'/='")                    \
    X(PERCENT_ASSIGN, "'%='")                  \
    X(AMP_ASSIGN, "'&='")                      \
    X(PIPE_ASSIGN, "'|='")                     \
    X(CARET_ASSIGN, "'^='")                    \
    X(SHL_ASSIGN, "'<<='")                     \
    X(SHR_ASSIGN, "'>>='")                     \
    X(EQ, "'=='")                              \
    X(NE, "'!='")                              \
    X(LE, "'<='")                              \
    X(GE, "'>='")                              \
    X(SHL, "'<<'")                             \
    X(SHR, "'>>'")                             \
    X(ANDAND, "'&&'")                          \
    X(OROR, "'||'")                            \
    X(ARROW, "'->'")                           \
    /* keywords */                             \
    X(KW_LET, "'let'")                         \
    X(KW_FN, "'fn'")                           \
    X(KW_DEFINE, "'define'")                   \
    X(KW_STRUCT, "'struct'")                   \
    X(KW_UNION, "'union'")                     \
    X(KW_ENUM, "'enum'")                       \
    X(KW_NAMESPACE, "'namespace'")             \
    X(KW_USING, "'using'")                     \
    X(KW_EXPORT, "'export'")                   \
    X(KW_IF, "'if'")                           \
    X(KW_ELSE, "'else'")                       \
    X(KW_FOR, "'for'")                         \
    X(KW_WHILE, "'while'")                     \
    X(KW_DO, "'do'")                           \
    X(KW_SWITCH, "'switch'")                   \
    X(KW_CASE, "'case'")                       \
    X(KW_DEFAULT, "'default'")                 \
    X(KW_BREAK, "'break'")                     \
    X(KW_CONTINUE, "'continue'")               \
    X(KW_FALLTHROUGH, "'fallthrough'")         \
    X(KW_RETURN, "'return'")                   \
    X(KW_GOTO, "'goto'")                       \
    X(KW_TRY, "'try'")                         \
    X(KW_CATCH, "'catch'")                     \
    X(KW_FINALLY, "'finally'")                 \
    X(KW_THROW, "'throw'")                     \
    X(KW_DEFER, "'defer'")                     \
    X(KW_CONST, "'const'")                     \
    X(KW_NEW, "'new'")                         \
    X(KW_SELF, "'self'")                       \
    X(KW_NULL, "'null'")                       \
    X(KW_TRUE, "'true'")                       \
    X(KW_FALSE, "'false'")                     \
    /* built-in type names (also keywords) */  \
    X(KW_BOOL, "'bool'")                       \
    X(KW_INT8, "'int8'")                       \
    X(KW_INT16, "'int16'")                     \
    X(KW_INT32, "'int32'")                     \
    X(KW_INT64, "'int64'")                     \
    X(KW_UINT8, "'uint8'")                     \
    X(KW_UINT16, "'uint16'")                   \
    X(KW_UINT32, "'uint32'")                   \
    X(KW_UINT64, "'uint64'")                   \
    X(KW_INT, "'int'")                         \
    X(KW_UINT, "'uint'")                       \
    X(KW_LONG, "'long'")                       \
    X(KW_ULONG, "'ulong'")                     \
    X(KW_BYTE, "'byte'")                       \
    X(KW_FLOAT, "'float'")                     \
    X(KW_DOUBLE, "'double'")                   \
    X(KW_CHAR, "'char'")                       \
    X(KW_STRING, "'string'")                   \
    X(KW_ANY, "'any'")                         \
    X(KW_VOID, "'void'")

typedef enum ec_TokenKind {
#define EC_TK_ENUM(name, desc) EC_TK_##name,
    EC_TOKEN_LIST(EC_TK_ENUM)
#undef EC_TK_ENUM
    EC_TK__COUNT
} ec_TokenKind;

#define EC_TK_FIRST_KEYWORD EC_TK_KW_LET
#define EC_TK_FIRST_TYPE_KW EC_TK_KW_BOOL
#define EC_TK_LAST_TYPE_KW  EC_TK_KW_VOID

static inline int ec_tk_is_type_kw(int k) {
    return k >= EC_TK_FIRST_TYPE_KW && k <= EC_TK_LAST_TYPE_KW;
}

/* Source span. Positions are 1-based; columns count code points; the end is
 * exclusive. */
typedef struct ec_Span {
    uint32_t line, col;
    uint32_t end_line, end_col;
} ec_Span;

typedef struct ec_Token {
    uint16_t kind;     /* ec_TokenKind */
    uint16_t flags;    /* EC_TOKF_* */
    uint32_t off, len; /* byte range in the source (MACRO: includes the '!') */
    ec_Span  span;
    union {
        uint64_t i;  /* INT */
        uint32_t cp; /* CHAR */
        struct {     /* STRING: decoded bytes; FLOAT: text without '_' */
            const char *s;
            size_t      n;
        } str;
    } v;
} ec_Token;

/* Set on a token that is the first on its line (used for error recovery and
 * by tools). */
#define EC_TOKF_LINE_START 0x1u

const char *ec_token_desc(int kind);

#endif /* EC_FRONT_TOKEN_H */
