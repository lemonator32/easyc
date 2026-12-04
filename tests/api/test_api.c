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

    (void)ec_load(S, "leak.ec", "int main() { return 0; }", 24, &m);
    EC_CHECK_EQ_U(ec_memory_used(S), c.live);
    ec_free(S);
    EC_CHECK_EQ_U(c.live, 0);
}

EC_TEST(api_load_reports_diagnostics) {
    const char *src = "int main() {\n    return x;\n}\n";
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
        EC_CHECK_EQ_U(d[0].line, 2);
        EC_CHECK_EQ_U(d[0].col, 12);
        EC_CHECK_STR(d[0].message, "undeclared identifier 'x'");

        ec_diagnostic_format(&d[0], src, strlen(src), 0, buf, sizeof buf);
        EC_CHECK_STR(buf, "main.ec:2:12: error: undeclared identifier 'x'\n"
                          " 2 |     return x;\n"
                          "   |            ^\n");
    }

    ec_clear_diagnostics(S);
    ec_diagnostics(S, &n);
    EC_CHECK_EQ_U(n, 0);
    ec_free(S);
}

typedef struct Sink {
    char   buf[512];
    size_t len;
} Sink;

static void sink_write(void *ud, const char *data, size_t len) {
    Sink *s = (Sink *)ud;
    if (len > sizeof s->buf - 1 - s->len) len = sizeof s->buf - 1 - s->len;
    memcpy(s->buf + s->len, data, len);
    s->len += len;
    s->buf[s->len] = '\0';
}

static ec_State *new_with_sink(Sink *out, uint64_t max_instructions) {
    ec_Config cfg;
    ec_config_init(&cfg);
    memset(out, 0, sizeof *out);
    cfg.out = sink_write;
    cfg.err = sink_write;
    cfg.io_ud = out;
    cfg.instruction_limit = max_instructions;
    return ec_new(&cfg);
}

EC_TEST(api_run_main) {
    const char *src = "int counter = 40;\n"
                      "int main() {\n"
                      "    counter += 2;\n"
                      "    print(\"answer=%d\", counter);\n"
                      "    return counter;\n"
                      "}\n";
    Sink out;
    ec_State *S = new_with_sink(&out, 0);
    ec_Module *m = NULL;
    int code = 0;
    EC_CHECK(S != NULL);
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "run.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK(m != NULL);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 42);
    EC_CHECK_STR(out.buf, "answer=42\n");
    /* Globals are initialized once; main can run again. */
    out.len = 0;
    out.buf[0] = '\0';
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 44);
    ec_free(S);
}

EC_TEST(api_runtime_error) {
    const char *src = "int get(int i) {\n"
                      "    int a[3];\n"
                      "    return a[i];\n"
                      "}\n"
                      "int main() { return get(5); }\n";
    Sink out;
    ec_State *S = new_with_sink(&out, 0);
    ec_Module *m = NULL;
    const ec_Diagnostic *d;
    size_t n = 0;
    int code = -1;
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "err.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_ERR_RUNTIME);
    EC_CHECK_EQ_I(code, 0);
    d = ec_diagnostics(S, &n);
    EC_CHECK_EQ_U(n, 1);
    if (n == 1) {
        EC_CHECK_EQ_U(d[0].line, 3);
        EC_CHECK_STR(d[0].message, "index 5 is out of range for an array of length 3");
    }
    EC_CHECK(strstr(out.buf, "at get (err.ec:3:") != NULL);
    EC_CHECK(strstr(out.buf, "at main (err.ec:5:") != NULL);
    ec_free(S);
}

EC_TEST(api_instruction_limit) {
    const char *src = "int main() { while (true) { } return 0; }";
    Sink out;
    ec_State *S = new_with_sink(&out, 10000);
    ec_Module *m = NULL;
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "loop.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, NULL), EC_ERR_LIMIT);
    EC_CHECK(strstr(out.buf, "instruction limit exceeded") != NULL);
    ec_free(S);
}

EC_TEST(api_interrupt) {
    const char *src = "int main() { while (true) { } return 0; }";
    Sink out;
    ec_State *S = new_with_sink(&out, 0);
    ec_Module *m = NULL;
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "loop.ec", src, strlen(src), &m), EC_OK);
    ec_interrupt(S); /* already pending when the loop starts */
    EC_CHECK_EQ_I(ec_run_main(S, m, NULL), EC_ERR_LIMIT);
    EC_CHECK(strstr(out.buf, "interrupted") != NULL);
    ec_free(S);
}

/* Every memory limit from "just enough for the state" upward must produce a
 * clean EC_ERR_MEMORY (or success) with no leaks or crashes. */
EC_TEST(api_memory_limit_during_load_and_run) {
    const char *src = "struct P { string name; int xs[..]; };\n"
                      "int main() {\n"
                      "    P ps[..];\n"
                      "    for (int i = 0; i < 200; i++) {\n"
                      "        P p = { .name = \"p\" + to_string(i) };\n"
                      "        array_push(p.xs, i);\n"
                      "        array_push(ps, p);\n"
                      "    }\n"
                      "    return ps.len;\n"
                      "}\n";
    size_t limit;
    int saw_ok = 0, saw_mem = 0;
    for (limit = 512; limit < 400000; limit = limit * 5 / 4) {
        Counter c = {0, 0};
        ec_Config cfg;
        ec_State *S;
        ec_Module *m = NULL;
        ec_Status st;
        int code = 0;
        ec_config_init(&cfg);
        cfg.alloc = counting_alloc;
        cfg.alloc_ud = &c;
        cfg.memory_limit = limit;
        S = ec_new(&cfg);
        if (!S) continue;
        st = ec_load(S, "mem.ec", src, strlen(src), &m);
        if (st == EC_OK) st = ec_run_main(S, m, &code);
        if (st == EC_OK) {
            saw_ok = 1;
            EC_CHECK_EQ_I(code, 200);
        } else {
            EC_CHECK_EQ_I(st, EC_ERR_MEMORY);
            saw_mem = 1;
        }
        EC_CHECK(ec_memory_peak(S) <= limit);
        ec_free(S);
        EC_CHECK_EQ_U(c.live, 0);
    }
    EC_CHECK(saw_ok);
    EC_CHECK(saw_mem);
}

EC_TEST(api_independent_states) {
    const char *src = "int g = 1;\nint main() { g *= 10; return g; }\n";
    ec_State *a = ec_new(NULL), *b = ec_new(NULL);
    ec_Module *ma = NULL, *mb = NULL;
    int ca = 0, cb = 0;
    if (!a || !b) {
        ec_free(a);
        ec_free(b);
        EC_CHECK(0);
        return;
    }
    EC_CHECK_EQ_I(ec_load(a, "a.ec", src, strlen(src), &ma), EC_OK);
    EC_CHECK_EQ_I(ec_load(b, "b.ec", src, strlen(src), &mb), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(a, ma, &ca), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(a, ma, &ca), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(b, mb, &cb), EC_OK);
    EC_CHECK_EQ_I(ca, 100);
    EC_CHECK_EQ_I(cb, 10);
    ec_free(a);
    ec_free(b);
}

EC_TEST(api_no_main) {
    const char *src = "int helper() { return 1; }";
    ec_State *S = ec_new(NULL);
    ec_Module *m = NULL;
    size_t n = 0;
    const ec_Diagnostic *d;
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "lib.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, NULL), EC_ERR_RUNTIME);
    d = ec_diagnostics(S, &n);
    EC_CHECK(n == 1 && strstr(d[0].message, "no 'int main()'") != NULL);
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

/* A program that allocates far more than the memory limit, but keeps little
 * alive, runs because the collector reclaims the garbage. */
EC_TEST(api_gc_reclaims_garbage) {
    const char *src = "struct Node { int v; Node *next; };\n"
                      "int main() {\n"
                      "    int kept = 0;\n"
                      "    for (int i = 0; i < 20000; i++) {\n"
                      "        Node *n = new Node;\n"
                      "        n->v = i;\n"
                      "        string s = string_repeat(\"x\", 200);\n"
                      "        int xs[] = new int[50];\n"
                      "        kept = n->v + s.len + xs.len;\n"
                      "    }\n"
                      "    return kept;\n"
                      "}\n";
    ec_Config cfg;
    ec_State *S;
    ec_Module *m = NULL;
    int code = 0;
    ec_config_init(&cfg);
    cfg.memory_limit = 4u << 20; /* the loop allocates roughly 10 MiB in total */
    S = ec_new(&cfg);
    EC_CHECK(S != NULL);
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "gc.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 19999 + 200 + 50);
    EC_CHECK(ec_gc_count(S) > 0);
    EC_CHECK(ec_memory_peak(S) <= cfg.memory_limit);
    ec_free(S);
}

/* Live data that outgrows the limit fails with EC_ERR_MEMORY, not a crash. */
EC_TEST(api_gc_live_data_exceeds_limit) {
    const char *src = "string keep[..];\n"
                      "int main() {\n"
                      "    for (int i = 0; i < 1000000; i++) array_push(keep, string_repeat(\"y\", 100));\n"
                      "    return 0;\n"
                      "}\n";
    ec_Config cfg;
    ec_State *S;
    ec_Module *m = NULL;
    ec_config_init(&cfg);
    cfg.memory_limit = 2u << 20;
    cfg.err = NULL;
    S = ec_new(&cfg);
    EC_CHECK(S != NULL);
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "live.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, NULL), EC_ERR_MEMORY);
    /* The state stays usable: dropping the module's data frees memory. */
    ec_collect_garbage(S);
    ec_free(S);
}

/* Out of memory inside try is not catchable. */
EC_TEST(api_memory_error_is_uncatchable) {
    const char *src = "string keep[..];\n"
                      "int main() {\n"
                      "    try {\n"
                      "        for (;;) array_push(keep, string_repeat(\"z\", 1000));\n"
                      "    } catch (error e) {\n"
                      "        return 1;\n"
                      "    }\n"
                      "    return 2;\n"
                      "}\n";
    ec_Config cfg;
    ec_State *S;
    ec_Module *m = NULL;
    int code = -1;
    ec_config_init(&cfg);
    cfg.memory_limit = 1u << 20;
    S = ec_new(&cfg);
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "oom.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_ERR_MEMORY);
    EC_CHECK_EQ_I(code, 0);
    ec_free(S);
}

EC_TEST(api_main_args) {
    const char *src = "int main(string args[]) {\n"
                      "    print(\"%d:%s:%s\", args.len, args[0], args[1]);\n"
                      "    return args.len;\n"
                      "}\n";
    const char *argv[] = {"first", "two words"};
    Sink out;
    ec_State *S = new_with_sink(&out, 0);
    ec_Module *m = NULL;
    int code = 0;
    if (!S) return;
    EC_CHECK_EQ_I(ec_set_args(S, -1, NULL), EC_ERR_ARG);
    EC_CHECK_EQ_I(ec_set_args(S, 2, argv), EC_OK);
    EC_CHECK_EQ_I(ec_load(S, "args.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 2);
    EC_CHECK_STR(out.buf, "2:first:two words\n");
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
    {"api_run_main", api_run_main},
    {"api_runtime_error", api_runtime_error},
    {"api_instruction_limit", api_instruction_limit},
    {"api_interrupt", api_interrupt},
    {"api_memory_limit_during_load_and_run", api_memory_limit_during_load_and_run},
    {"api_independent_states", api_independent_states},
    {"api_no_main", api_no_main},
    {"api_rejects_bad_arguments", api_rejects_bad_arguments},
    {"api_gc_reclaims_garbage", api_gc_reclaims_garbage},
    {"api_gc_live_data_exceeds_limit", api_gc_live_data_exceeds_limit},
    {"api_memory_error_is_uncatchable", api_memory_error_is_uncatchable},
    {"api_main_args", api_main_args},
};

int main(int argc, char **argv) {
    return ectest_run(cases, sizeof cases / sizeof cases[0], argc, argv);
}
