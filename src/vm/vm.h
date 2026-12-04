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
    uint32_t         dline; /* debug hook: the line last reported in this frame (0: none) */
    size_t           base; /* index of slot 0 in the value stack */
} ec_Frame;

/* Run function `func` of module `m`, after the module's global
 * initializers if they have not run yet. The `nargs` argument slots are
 * copied into the new frame. On success the first `nresults` result slots
 * are copied to `results` (may be NULL).
 *
 * Runs nest: a native function may start another run. An uncaught error of
 * a top-level run is reported to the diagnostics list and the error sink; a
 * nested run only records it (ec_last_error, S->nested_errv) for the
 * native to return. A top-level run in EC_LIMIT_YIELD mode returns
 * EC_YIELD when its budget runs out, leaving its frames in place for
 * ec_vm_resume. */
ec_Status ec_vm_run(ec_State *S, ec_Module *m, uint32_t func, const ec_Value *args,
                    uint32_t nargs, ec_Value *results, uint32_t nresults);

/* Run the global initializers of m and of the files it imports that have
 * not run yet (EC_OK at once if m's have). */
ec_Status ec_vm_init(ec_State *S, ec_Module *m);

/* Abandon a suspended run: initializers it had not finished run again. */
void ec_vm_cancel(ec_State *S);

/* Continue a run that returned EC_YIELD, with a fresh budget. */
ec_Status ec_vm_resume(ec_State *S, ec_Value *results, uint32_t nresults);

void ec_vm_free(ec_State *S);

/* Formatting helpers (vm/format.c). Output is appended to S->scratch. */
int  ec_format_print(ec_State *S, const ec_Fmt *f, const ec_Value *args);
int  ec_format_value(ec_State *S, ec_Value v, int kind);
const char *ec_kind_name(int kind);
/* Append "TYPE\nVALUE" for the value at v, described by desc (vm/show.c). */
int  ec_show_value(ec_State *S, const char *desc, const ec_Value *v);
/* The value at v, described by desc, as text without its type, shortened to
 * fit buf (n bytes, at least 5). For messages that quote a value. */
void ec_show_short(ec_State *S, const char *desc, const ec_Value *v, char *buf, size_t n);

#endif /* EC_VM_VM_H */
