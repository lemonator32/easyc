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

/* A function registered by the host (ec_register_native): its name and its
 * signature in the letter code of vm/stdlib.h. */
typedef struct ec_HostSig {
    const char *name;
    const char *sig;
} ec_HostSig;

/* Is `name` a built-in function, type or constant? */
int ec_check_is_builtin(const char *name);

/* Returns 0 if the module type-checks, -1 if errors were reported. */
int ec_check(ec_Arena *arena, ec_Interns *interns, ec_DiagList *diags, ec_Ast *ast,
             const ec_HostSig *host, size_t nhost);

#endif /* EC_SEMA_CHECK_H */
