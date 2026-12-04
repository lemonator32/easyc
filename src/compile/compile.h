/*
 * compile.h - bytecode generation from a checked AST.
 */
#ifndef EC_COMPILE_COMPILE_H
#define EC_COMPILE_COMPILE_H

#include "front/ast.h"
#include "vm/module.h"

typedef struct ec_State ec_State;

/* Compile the type-checked files of one load (sema/check.h): mods[i] is set
 * to the module of files[i], a new module for each new file (keeping a copy
 * of its source srcs[i], lens[i]) and the earlier module for each reused one.
 * The new modules belong to the caller (link them into the state's module
 * list). Returns 0, or -1 on failure (out of memory, or limits reported as
 * diagnostics), after freeing the new modules. */
int ec_compile(ec_State *S, const ec_Ast *host, ec_Ast **files, size_t nfiles,
               const char *const *srcs, const size_t *lens, ec_Module **mods);

/* The index of the function named `name` in m->funcs, or -1 if there is
 * none (the global initializers are never found). Names are unique within a
 * module, so there is at most one match. */
int32_t ec_module_find_func(const ec_Module *m, const char *name);

/* Release a module's memory (not its heap objects). */
void ec_module_free(ec_State *S, ec_Module *m);

#endif /* EC_COMPILE_COMPILE_H */
