/*
 * easyc.c - implementation of the public API in include/easyc.h.
 */
#include "api/state.h"

#include <string.h>

const char *ec_version(void) {
    return EC_VERSION_STRING;
}

const char *ec_status_name(ec_Status status) {
    switch (status) {
    case EC_OK: return "EC_OK";
    case EC_ERR_LOAD: return "EC_ERR_LOAD";
    case EC_ERR_RUNTIME: return "EC_ERR_RUNTIME";
    case EC_ERR_MEMORY: return "EC_ERR_MEMORY";
    case EC_ERR_LIMIT: return "EC_ERR_LIMIT";
    case EC_ERR_ARG: return "EC_ERR_ARG";
    case EC_YIELD: return "EC_YIELD";
    case EC_INCOMPLETE: return "EC_INCOMPLETE";
    }
    return "EC_UNKNOWN";
}

void ec_config_init(ec_Config *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof *cfg);
    cfg->struct_size = sizeof *cfg;
    cfg->limit_mode = EC_LIMIT_ERROR;
}

ec_State *ec_new(const ec_Config *user) {
    ec_Config cfg;
    ec_Alloc A;
    ec_State *S;

    ec_config_init(&cfg);
    if (user) {
        /* Hosts built against an older header pass a smaller struct; fields
         * they don't know about keep their defaults. */
        size_t n = user->struct_size;
        if (n < sizeof user->struct_size) return NULL;
        if (n > sizeof cfg) n = sizeof cfg;
        memcpy(&cfg, user, n);
        cfg.struct_size = sizeof cfg;
    }

    ec_alloc_init(&A, cfg.alloc, cfg.alloc_ud, cfg.memory_limit);
    S = (ec_State *)ec_mem_alloc(&A, sizeof *S);
    if (!S) return NULL;
    memset(S, 0, sizeof *S);

    S->alloc = A;
    ec_diag_init(&S->diags, &S->alloc);
    S->out = cfg.out;
    S->err = cfg.err;
    S->io_ud = cfg.io_ud;
    S->instruction_limit = cfg.instruction_limit;
    S->limit_mode = cfg.limit_mode;
    S->interrupted = 0;
    return S;
}

void ec_free(ec_State *S) {
    ec_Alloc A;
    if (!S) return;
    ec_diag_free(&S->diags);
    A = S->alloc; /* S lives inside its own allocator; copy before freeing */
    ec_mem_free(&A, S, sizeof *S);
}

size_t ec_memory_used(const ec_State *S) {
    return S ? S->alloc.used : 0;
}

size_t ec_memory_peak(const ec_State *S) {
    return S ? S->alloc.peak : 0;
}

void ec_interrupt(ec_State *S) {
    if (S) S->interrupted = 1;
}

const ec_Diagnostic *ec_diagnostics(const ec_State *S, size_t *count) {
    if (!S) {
        if (count) *count = 0;
        return NULL;
    }
    if (count) *count = S->diags.count;
    return S->diags.items;
}

void ec_clear_diagnostics(ec_State *S) {
    if (S) ec_diag_clear(&S->diags);
}

size_t ec_diagnostic_format(const ec_Diagnostic *d, const char *src, size_t src_len,
                            unsigned flags, char *buf, size_t buf_size) {
    if (!d) {
        if (buf && buf_size) buf[0] = '\0';
        return 0;
    }
    return ec_diag_format(d, src, src_len, flags, buf, buf_size);
}

ec_Status ec_load(ec_State *S, const char *name, const char *src, size_t len, ec_Module **out) {
    if (out) *out = NULL;
    if (!S || (!src && len)) return EC_ERR_ARG;
    if (!name) name = "<input>";

    /* Milestone 0: the front end does not exist yet. */
    if (ec_diag_add(&S->diags, EC_SEV_ERROR, name, 1, 1, 0, 0, "%s",
                    "the EasyC compiler is not implemented yet") != 0) {
        return EC_ERR_MEMORY;
    }
    return EC_ERR_LOAD;
}

ec_Status ec_run_main(ec_State *S, ec_Module *m, int *exit_code) {
    if (exit_code) *exit_code = 0;
    if (!S || !m) return EC_ERR_ARG;
    return EC_ERR_RUNTIME; /* unreachable until ec_load can produce modules */
}
