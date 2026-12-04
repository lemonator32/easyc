/*
 * compile.h - bytecode generation from a checked AST.
 */
#ifndef EC_COMPILE_COMPILE_H
#define EC_COMPILE_COMPILE_H

#include "front/ast.h"
#include "vm/module.h"

typedef struct ec_State ec_State;

/* Compile a type-checked AST into a new module owned by the caller (link it
 * into the state's module list). Returns 0, or -1 on failure (out of memory,
 * or limits reported as diagnostics). */
int ec_compile(ec_State *S, const ec_Ast *ast, ec_Module **out);

/* Release a module's memory (not its heap objects). */
void ec_module_free(ec_State *S, ec_Module *m);

#endif /* EC_COMPILE_COMPILE_H */
