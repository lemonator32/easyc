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
 * `diags`. Lines are numbered from `first_line` (normally 1). `prelude` (may be NULL) is an already parsed AST, parsed with the
 * same interns, whose type names are visible in `src`, as are the `ntypes`
 * interned names in `types` (the types exported by imported files). Returns 0 if parsing succeeded without errors, -1 otherwise (the
 * partial AST is still usable for further checking). Out-of-memory sets
 * arena->oom.
 *
 * Statements at the top level (top-level code, D_STMT) are accepted unless
 * `flags` has EC_PARSE_DECLS_ONLY. */
enum { EC_PARSE_DECLS_ONLY = 1 };
int ec_parse(ec_Arena *arena, ec_Interns *interns, ec_DiagList *diags, const char *file,
             const char *src, size_t len, const ec_Ast *prelude, const char *const *types,
             size_t ntypes, uint32_t first_line, unsigned flags, ec_Ast *out);

/* An `import "path";` found by ec_prescan: the decoded path (NUL-terminated)
 * and the span of the string literal. */
typedef struct ec_ImportRef {
    const char *path;
    size_t      len;
    ec_Span     span;
} ec_ImportRef;

typedef struct ec_Prescan {
    ec_ImportRef *imports;
    size_t        nimports;
    const char  **types; /* interned names of the exported structs, enums and typedefs */
    size_t        ntypes;
} ec_Prescan;

/* A quick lexical scan of a file's top level for module loading: what it
 * imports and which type names it exports (every type name if all_exported) (so files that import it can be
 * parsed before it is). Errors are left for ec_parse to report. Returns -1
 * if out of memory. */
int ec_prescan(ec_Arena *arena, ec_Interns *interns, const char *file, const char *src,
               size_t len, int all_exported, ec_Prescan *out);

#endif /* EC_FRONT_PARSER_H */
