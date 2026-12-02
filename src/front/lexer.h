/*
 * lexer.h - turns UTF-8 source into an array of tokens.
 */
#ifndef EC_FRONT_LEXER_H
#define EC_FRONT_LEXER_H

#include "core/arena.h"
#include "core/diag.h"
#include "front/token.h"

typedef struct ec_TokenArray {
    ec_Alloc *A;
    ec_Token *items;
    size_t    count, cap;
    /* Set when the input ended inside a construct that more input could
     * complete (an unterminated block comment). Used by the REPL. */
    int incomplete;
} ec_TokenArray;

/* Lex src into out (always terminated by an EOF token). Literal payloads are
 * allocated in arena. Lexical errors are added to diags and produce ERROR
 * tokens. Returns 0, or -1 if memory ran out. */
int ec_lex(ec_Alloc *A, ec_Arena *arena, ec_DiagList *diags, const char *file, const char *src,
           size_t len, ec_TokenArray *out);

void ec_tokens_free(ec_TokenArray *t);

#endif /* EC_FRONT_LEXER_H */
