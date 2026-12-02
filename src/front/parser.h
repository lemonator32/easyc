/*
 * parser.h - recursive-descent parser: tokens -> AST.
 */
#ifndef EC_FRONT_PARSER_H
#define EC_FRONT_PARSER_H

#include "core/arena.h"
#include "core/diag.h"
#include "front/ast.h"
#include "front/lexer.h"

/* Maximum nesting of expressions, statements and types. Keeps the C stack
 * bounded: deepest inputs need a few hundred KiB in unoptimized builds, so
 * WebAssembly hosts should link with a stack of at least 1 MiB (the
 * toolchains default to 64 KiB). */
#define EC_MAX_NESTING 128

typedef struct ec_ParseResult {
    ec_Node *module;     /* MODULE node; may be partial if there were errors */
    int      incomplete; /* input ended early (unclosed bracket, comment, ...) */
    int      oom;        /* memory ran out; the result is unusable */
} ec_ParseResult;

/* Parse a whole file. The token array may be modified (to split '>>' in
 * generic argument lists). */
ec_ParseResult ec_parse(ec_Alloc *A, ec_Arena *arena, ec_DiagList *diags, const char *file,
                        const char *src, ec_TokenArray *tokens);

#endif /* EC_FRONT_PARSER_H */
