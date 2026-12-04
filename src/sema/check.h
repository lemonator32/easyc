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

#include "core/arena.h"
#include "core/diag.h"
#include "front/ast.h"
#include "front/intern.h"
#include "sema/types.h"

/* Is `name` a built-in function, type or constant? */
int ec_check_is_builtin(const char *name);

/* Returns 0 if the module type-checks, -1 if errors were reported.
 * Declarations marked is_host (the host's declarations and native function
 * prototypes, api/embed.c) are checked like the program's own, except that
 * native functions have no body. Diagnostics name each declaration's file. */
int ec_check(ec_Arena *arena, ec_Interns *interns, ec_DiagList *diags, ec_Ast *ast);

#endif /* EC_SEMA_CHECK_H */
