/*
 * parser.h - recursive-descent parser producing an ec_Ast.
 */
#ifndef EC_FRONT_PARSER_H
#define EC_FRONT_PARSER_H

#include "core/arena.h"
#include "core/diag.h"
#include "front/ast.h"
#include "front/intern.h"

/* Parse `src` into *out. Nodes are allocated from `arena`. Errors go to
 * `diags`. `prelude` (may be NULL) is an already parsed AST, parsed with the
 * same interns, whose type names are visible in `src`. Returns 0 if parsing succeeded without errors, -1 otherwise (the
 * partial AST is still usable for further checking). Out-of-memory sets
 * arena->oom. */
int ec_parse(ec_Arena *arena, ec_Interns *interns, ec_DiagList *diags, const char *file,
             const char *src, size_t len, const ec_Ast *prelude, ec_Ast *out);

#endif /* EC_FRONT_PARSER_H */
