/*
 * check.h - name resolution and static type checking.
 *
 * Annotates the AST in place: every expression gets a type (and a constant
 * value where it has one), identifiers and calls get their symbols, and
 * implicit conversions become explicit E_CONV nodes. After a successful check
 * every expression has a concrete type (no untyped constants remain).
 */
#ifndef EC_SEMA_CHECK_H
#define EC_SEMA_CHECK_H

#include "core/alloc.h"
#include "core/arena.h"
#include "core/diag.h"
#include "front/ast.h"
#include "front/intern.h"
#include "sema/types.h"

/* Is `name` a built-in function, type or constant? */
int ec_check_is_builtin(const char *name);

/* Check the files of one load together (spec 9), each in its own top-level
 * scope; `host` (may be NULL) holds the host's declarations and native
 * function prototypes (api/embed.c), visible in every file and checked like
 * the program's own, except that native functions have no body. Each file's
 * `imports` say whose exports it sees, and every declaration's `unit` is the
 * index of its file in `files`. Files marked `reused` were compiled by an
 * earlier load: their declarations are checked, their function bodies are
 * not. Returns 0 if everything type-checks, -1 if errors were reported.
 * Diagnostics name each declaration's file. */
int ec_check(ec_Arena *arena, ec_Interns *interns, ec_DiagList *diags, ec_Ast *host,
             ec_Ast **files, size_t nfiles);

/* The value descriptor of type t for vm/show.c: its name, a newline, then
 * its layout (grammar in check.c). Allocated with A (free with
 * ec_mem_free_str); NULL when out of memory. */
char *ec_type_show_desc(ec_Alloc *A, const ec_Type *t);

#endif /* EC_SEMA_CHECK_H */
