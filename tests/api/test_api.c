/*
 * test_api.c - exercises include/easyc.h through the public API only.
 * Links against the shared library when one is built, so it also checks
 * that every entry point is exported.
 */
#include "easyc.h"
#include "ectest.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

typedef struct Counter {
    size_t live;
    size_t allocs;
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
    if (q) {
        c->live = c->live - old_size + new_size;
        c->allocs++;
    }
    return q;
}

EC_TEST(api_version) {
    EC_CHECK_STR(ec_version(), EC_VERSION_STRING);
}

EC_TEST(api_status_names) {
    EC_CHECK_STR(ec_status_name(EC_OK), "EC_OK");
    EC_CHECK_STR(ec_status_name(EC_ERR_LOAD), "EC_ERR_LOAD");
    EC_CHECK_STR(ec_status_name(EC_INCOMPLETE), "EC_INCOMPLETE");
    EC_CHECK_STR(ec_status_name((ec_Status)999), "EC_UNKNOWN");
}

EC_TEST(api_new_free_defaults) {
    ec_State *S = ec_new(NULL);
    EC_CHECK(S != NULL);
    EC_CHECK(ec_memory_used(S) > 0);
    EC_CHECK(ec_memory_peak(S) >= ec_memory_used(S));
    ec_interrupt(S);
    ec_free(S);
    ec_free(NULL);
}

EC_TEST(api_config_requires_struct_size) {
    ec_Config cfg;
    memset(&cfg, 0, sizeof cfg); /* forgot ec_config_init */
    EC_CHECK(ec_new(&cfg) == NULL);

    ec_config_init(&cfg);
    EC_CHECK_EQ_U(cfg.struct_size, sizeof cfg);
}

EC_TEST(api_config_from_older_host) {
    /* A host compiled against a header whose ec_Config ended before `out`
     * must still work; later fields take their defaults. */
    Counter c = {0, 0};
    ec_Config cfg;
    ec_State *S;
    ec_config_init(&cfg);
    cfg.alloc = counting_alloc;
    cfg.alloc_ud = &c;
    cfg.out = (ec_WriteFn)NULL;
    cfg.struct_size = offsetof(ec_Config, out);
    S = ec_new(&cfg);
    EC_CHECK(S != NULL);
    EC_CHECK(c.allocs > 0); /* the custom allocator was honored */
    ec_free(S);
    EC_CHECK_EQ_U(c.live, 0);
}

EC_TEST(api_memory_limit_too_small) {
    ec_Config cfg;
    ec_config_init(&cfg);
    cfg.memory_limit = 16;
    EC_CHECK(ec_new(&cfg) == NULL);
}

EC_TEST(api_no_leaks) {
    Counter c = {0, 0};
    ec_Config cfg;
    ec_State *S;
    ec_Module *m = NULL;

    ec_config_init(&cfg);
    cfg.alloc = counting_alloc;
    cfg.alloc_ud = &c;
    S = ec_new(&cfg);
    EC_CHECK(S != NULL);
    if (!S) return;
    EC_CHECK_EQ_U(ec_memory_used(S), c.live);

    (void)ec_load(S, "leak.ec", "fn int main() { return 0; }", 27, &m);
    EC_CHECK_EQ_U(ec_memory_used(S), c.live);
    ec_free(S);
    EC_CHECK_EQ_U(c.live, 0);
}

EC_TEST(api_load_reports_diagnostics) {
    const char *src = "fn int main() { return 0; }";
    ec_State *S = ec_new(NULL);
    ec_Module *m = (ec_Module *)&m; /* must be reset to NULL */
    const ec_Diagnostic *d;
    size_t n = 99;
    char buf[256];

    EC_CHECK(S != NULL);
    if (!S) return;

    EC_CHECK_EQ_I(ec_load(S, "main.ec", src, strlen(src), &m), EC_ERR_LOAD);
    EC_CHECK(m == NULL);

    d = ec_diagnostics(S, &n);
    EC_CHECK_EQ_U(n, 1);
    if (n == 1) {
        EC_CHECK_EQ_I(d[0].severity, EC_SEV_ERROR);
        EC_CHECK_STR(d[0].file, "main.ec");
        EC_CHECK_EQ_U(d[0].line, 0);
        EC_CHECK(strstr(d[0].message, "not implemented") != NULL);
    }
    ec_clear_diagnostics(S);

    /* a parse error, rendered with a snippet */
    src = "fn int main() { return 0 }";
    EC_CHECK_EQ_I(ec_load(S, "main.ec", src, strlen(src), &m), EC_ERR_LOAD);
    d = ec_diagnostics(S, &n);
    EC_CHECK_EQ_U(n, 1);
    if (n == 1) {
        ec_diagnostic_format(&d[0], src, strlen(src), 0, buf, sizeof buf);
        EC_CHECK_STR(buf, "main.ec:1:26: error: expected ';' after the return value, found '}'\n"
                          " 1 | fn int main() { return 0 }\n"
                          "   |                          ^\n");
    }

    ec_clear_diagnostics(S);
    ec_diagnostics(S, &n);
    EC_CHECK_EQ_U(n, 0);
    ec_free(S);
}

EC_TEST(api_rejects_bad_arguments) {
    ec_State *S = ec_new(NULL);
    size_t n = 99;
    int code = 42;
    char buf[4] = "xyz";

    EC_CHECK_EQ_I(ec_load(NULL, "x", "", 0, NULL), EC_ERR_ARG);
    EC_CHECK_EQ_I(ec_load(S, "x", NULL, 5, NULL), EC_ERR_ARG);
    EC_CHECK_EQ_I(ec_run_main(S, NULL, &code), EC_ERR_ARG);
    EC_CHECK_EQ_I(code, 0);
    EC_CHECK(ec_diagnostics(NULL, &n) == NULL);
    EC_CHECK_EQ_U(n, 0);
    EC_CHECK_EQ_U(ec_diagnostic_format(NULL, NULL, 0, 0, buf, sizeof buf), 0);
    EC_CHECK_STR(buf, "");
    EC_CHECK_EQ_U(ec_memory_used(NULL), 0);
    ec_interrupt(NULL);
    ec_clear_diagnostics(NULL);
    ec_free(S);
}

static const ectest_case cases[] = {
    {"api_version", api_version},
    {"api_status_names", api_status_names},
    {"api_new_free_defaults", api_new_free_defaults},
    {"api_config_requires_struct_size", api_config_requires_struct_size},
    {"api_config_from_older_host", api_config_from_older_host},
    {"api_memory_limit_too_small", api_memory_limit_too_small},
    {"api_no_leaks", api_no_leaks},
    {"api_load_reports_diagnostics", api_load_reports_diagnostics},
    {"api_rejects_bad_arguments", api_rejects_bad_arguments},
};

int main(int argc, char **argv) {
    return ectest_run(cases, sizeof cases / sizeof cases[0], argc, argv);
}
