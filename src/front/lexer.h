/*
 * lexer.h - turns UTF-8 source into tokens.
 *
 * The lexer only splits the input; literal values are decoded by the parser
 * (ec_lex_*_value helpers below), which reports errors with full context.
 */
#ifndef EC_FRONT_LEXER_H
#define EC_FRONT_LEXER_H

#include "core/diag.h"
#include "front/token.h"

#include <stdint.h>

typedef struct ec_Lexer {
    const char  *src;
    size_t       len;
    size_t       pos;
    ec_Pos       cur;
    const char  *file;
    ec_DiagList *diags;
} ec_Lexer;

void     ec_lex_init(ec_Lexer *L, const char *file, const char *src, size_t len, ec_DiagList *d);
ec_Token ec_lex_next(ec_Lexer *L);

/* Report an error at a span through the lexer's diagnostic list. */
void ec_lex_error(ec_DiagList *d, const char *file, ec_Span sp, const char *fmt, ...)
    EC_PRINTF_LIKE(4, 5);

/* Literal decoding. Each returns 0 on success, or -1 after reporting an error. */
int ec_lex_int_value(ec_DiagList *d, const char *file, const ec_Token *t, uint64_t *out);
int ec_lex_float_value(ec_DiagList *d, const char *file, const ec_Token *t, double *out);
int ec_lex_char_value(ec_DiagList *d, const char *file, const ec_Token *t, uint32_t *out);
/* Decodes into buf (at least t->len bytes; escapes never expand). */
int ec_lex_string_value(ec_DiagList *d, const char *file, const ec_Token *t, char *buf,
                        size_t *out_len);

/* UTF-8 helpers shared with the runtime. */
size_t ec_utf8_encode(uint32_t cp, char out[4]);
/* Decodes one code point at s[0..n); returns bytes consumed (>= 1). Invalid
 * sequences decode as U+FFFD consuming one byte. */
size_t ec_utf8_decode(const unsigned char *s, size_t n, uint32_t *cp);

#endif /* EC_FRONT_LEXER_H */
