/*
 * state.h - internal layout of ec_State.
 */
#ifndef EC_API_STATE_H
#define EC_API_STATE_H

#include "core/alloc.h"
#include "core/diag.h"
#include "easyc.h"

struct ec_State {
    ec_Alloc     alloc;
    ec_DiagList  diags;

    ec_WriteFn   out;
    ec_WriteFn   err;
    void        *io_ud;

    uint64_t     instruction_limit;
    ec_LimitMode limit_mode;

    /* Written by ec_interrupt(), possibly from a signal handler. A plain
     * volatile int keeps us off <signal.h>/<stdatomic.h>, which some targets
     * (MSVC, WASI) lack or restrict. */
    volatile int interrupted;
};

#endif /* EC_API_STATE_H */
