/*
 * easyc.c - implementation of the public API in include/easyc.h.
 */
#include "api/state.h"
#include "core/arena.h"
#include "front/lexer.h"
#include "front/parser.h"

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

/* Lex and parse src. On EC_OK the arena holds the tree; the caller frees the
 * arena and tokens in every case. */
static ec_Status front_end(ec_State *S, const char *name, const char *src, size_t len,
                           ec_Arena *arena, ec_TokenArray *toks, ec_ParseResult *pr) {
    size_t errors_before = S->diags.error_count;

    memset(pr, 0, sizeof *pr);
    if (len > UINT32_MAX - 1) {
        if (ec_diag_add(&S->diags, EC_SEV_ERROR, name, 0, 0, 0, 0, "%s",
                        "source file is too large (limit 4 GiB)") != 0)
            return EC_ERR_MEMORY;
        return EC_ERR_LOAD;
    }
    if (ec_lex(&S->alloc, arena, &S->diags, name, src, len, toks) != 0) return EC_ERR_MEMORY;
    *pr = ec_parse(&S->alloc, arena, &S->diags, name, src, toks);
    if (pr->oom) return EC_ERR_MEMORY;
    if (S->diags.error_count > errors_before) return pr->incomplete ? EC_INCOMPLETE : EC_ERR_LOAD;
    return EC_OK;
}

ec_Status ec_check(ec_State *S, const char *name, const char *src, size_t len, unsigned flags) {
    ec_Arena arena;
    ec_TokenArray toks;
    ec_ParseResult pr;
    ec_Status st;

    if (!S || (!src && len)) return EC_ERR_ARG;
    if (!name) name = "<input>";

    ec_arena_init(&arena, &S->alloc);
    memset(&toks, 0, sizeof toks);
    st = front_end(S, name, src, len, &arena, &toks, &pr);
    if (st == EC_OK && (flags & EC_CHECK_DUMP_AST) && S->out) {
        ec_ast_dump(pr.module, toks.items, src, !(flags & EC_CHECK_NO_SPANS), S->out, S->io_ud);
    }
    ec_tokens_free(&toks);
    ec_arena_free(&arena);
    if (st == EC_ERR_MEMORY && S->alloc.limit_hit) {
        ec_diag_add(&S->diags, EC_SEV_ERROR, name, 0, 0, 0, 0, "%s", "memory limit exceeded");
    }
    return st;
}

ec_Status ec_load(ec_State *S, const char *name, const char *src, size_t len, ec_Module **out) {
    ec_Status st;
    if (out) *out = NULL;
    if (!S || (!src && len)) return EC_ERR_ARG;
    if (!name) name = "<input>";

    st = ec_check(S, name, src, len, 0);
    if (st == EC_INCOMPLETE) return EC_ERR_LOAD;
    if (st != EC_OK) return st;

    /* Milestone 1: parsing works; name resolution, type checking and code
     * generation arrive in milestone 2. */
    if (ec_diag_add(&S->diags, EC_SEV_ERROR, name, 0, 0, 0, 0, "%s",
                    "running programs is not implemented yet (only 'easyc check' works)") != 0) {
        return EC_ERR_MEMORY;
    }
    return EC_ERR_LOAD;
}

ec_Status ec_run_main(ec_State *S, ec_Module *m, int *exit_code) {
    if (exit_code) *exit_code = 0;
    if (!S || !m) return EC_ERR_ARG;
    return EC_ERR_RUNTIME; /* unreachable until ec_load can produce modules */
}
