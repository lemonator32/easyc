/*
 * vm.h - the bytecode interpreter (internal).
 */
#ifndef EC_VM_VM_H
#define EC_VM_VM_H

#include "easyc.h"
#include "vm/module.h"
#include "vm/value.h"

typedef struct ec_Frame {
    const ec_Module *mod;
    const ec_Func   *fn;
    uint32_t         pc;   /* saved resume point (callers) */
    size_t           base; /* index of slot 0 in the value stack */
} ec_Frame;

/* Run function `func` of module `m` with no arguments. On success the first
 * `nresults` result slots are copied to `results` (may be NULL). Uncaught
 * errors are reported to the diagnostics list and the error sink. */
ec_Status ec_vm_run(ec_State *S, ec_Module *m, uint32_t func, ec_Value *results,
                    uint32_t nresults);

void ec_vm_free(ec_State *S);

/* Formatting helpers (vm/format.c). Output is appended to S->scratch. */
int  ec_format_print(ec_State *S, const ec_Fmt *f, const ec_Value *args);
int  ec_format_value(ec_State *S, ec_Value v, int kind);
const char *ec_kind_name(int kind);

#endif /* EC_VM_VM_H */
