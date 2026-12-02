/*
 * fuzz_check.c - fuzz target for the front end (lexer, parser, AST dump).
 *
 * Builds as a libFuzzer target (clang -fsanitize=fuzzer, see EC_FUZZ in
 * CMakeLists.txt) or links with smoke_main.c for a deterministic run in CI.
 * Any crash, sanitizer report, leak, or broken invariant is a bug.
 */
#include "easyc.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct Counter {
    size_t live;
} Counter;

static void *counting_alloc(void *ud, void *p, size_t old_size, size_t new_size) {
    Counter *c = (Counter *)ud;
    void *q;
    if (new_size == 0) {
        free(p);
        c->live -= old_size;
        return NULL;
    }
    q = realloc(p, new_size);
    if (q) c->live = c->live - old_size + new_size;
    return q;
}

static void discard(void *ud, const char *data, size_t len) {
    (void)data;
    *(size_t *)ud += len;
}

static void check_invariants(ec_State *S, ec_Status st) {
    size_t n = 0, i;
    const ec_Diagnostic *d = ec_diagnostics(S, &n);
    if (st == EC_OK && n != 0) {
        fprintf(stderr, "fuzz: EC_OK with %u diagnostics\n", (unsigned)n);
        abort();
    }
    if ((st == EC_ERR_LOAD || st == EC_INCOMPLETE) && n == 0) {
        fprintf(stderr, "fuzz: %s without diagnostics\n", ec_status_name(st));
        abort();
    }
    for (i = 0; i < n; i++) {
        if (!d[i].message || (d[i].end_line && d[i].end_line < d[i].line)) {
            fprintf(stderr, "fuzz: malformed diagnostic %u\n", (unsigned)i);
            abort();
        }
    }
}

static void run_once(const char *src, size_t len, size_t memory_limit) {
    Counter c = {0};
    size_t written = 0;
    ec_Config cfg;
    ec_State *S;
    ec_Status st;

    ec_config_init(&cfg);
    cfg.alloc = counting_alloc;
    cfg.alloc_ud = &c;
    cfg.memory_limit = memory_limit;
    cfg.out = discard;
    cfg.io_ud = &written;
    S = ec_new(&cfg);
    if (!S) return; /* limit smaller than the state itself */

    st = ec_check(S, "fuzz.ec", src, len, EC_CHECK_DUMP_AST);
    if (st != EC_ERR_MEMORY) check_invariants(S, st);
    ec_clear_diagnostics(S);
    {
        ec_Module *m = NULL;
        st = ec_load(S, "fuzz.ec", src, len, &m);
        if (st == EC_OK && !m) abort();
    }
    ec_free(S);
    if (c.live != 0) {
        fprintf(stderr, "fuzz: %u bytes leaked\n", (unsigned)c.live);
        abort();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    run_once((const char *)data, size, 64u * 1024u * 1024u);
    /* also exercise out-of-memory paths at a limit derived from the input */
    if (size > 0) run_once((const char *)data, size, 1024u + (size_t)data[0] * 64u);
    return 0;
}
