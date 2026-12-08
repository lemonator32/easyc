/*
 * test_api.c - exercises include/easyc.h through the public API only.
 * Links against the shared library when one is built, so it also checks
 * that every entry point is exported.
 */
#include "easyc.h"
#include "ectest.h"

#include <stddef.h>
#include <stdio.h>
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

/* Map order is insertion order, whatever the hash seed. */
EC_TEST(api_hash_seed) {
    static const char src[] = "int main() {\n"
                              "    int m[string];\n"
                              "    for (int i = 0; i < 50; i++) m[format(\"k%d\", i * 7 % 50)] = i;\n"
                              "    for (int i = 0; i < 50; i += 3) map_remove(m, format(\"k%d\", i));\n"
                              "    for (string k : m) print(\"%s=%d\", k, m[k]);\n"
                              "    return m.len;\n"
                              "}\n";
    static const uint64_t seeds[] = {0, 1, 0xdeadbeefcafef00dull};
    char first[sizeof ((Sink *)0)->buf];
    size_t i;
    first[0] = '\0';
    for (i = 0; i < sizeof seeds / sizeof seeds[0]; i++) {
        Sink out;
        ec_Config cfg;
        ec_State *S;
        ec_Module *m = NULL;
        int code = 0;
        ec_config_init(&cfg);
        EC_CHECK_EQ_U(cfg.hash_seed, 0);
        memset(&out, 0, sizeof out);
        cfg.out = sink_write;
        cfg.io_ud = &out;
        cfg.hash_seed = seeds[i];
        S = ec_new(&cfg);
        EC_CHECK(S != NULL);
        if (!S) return;
        EC_CHECK_EQ_I(ec_load(S, "seed.ec", src, strlen(src), &m), EC_OK);
        EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
        EC_CHECK_EQ_I(code, 33);
        if (i == 0) {
            memcpy(first, out.buf, out.len + 1);
            EC_CHECK(strncmp(first, "k0=0\nk7=1\n", 10) != 0); /* k0 was removed */
            EC_CHECK(strncmp(first, "k7=1\nk14=2\n", 11) == 0);
        } else {
            EC_CHECK_STR(out.buf, first);
        }
        ec_free(S);
    }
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
    /* Without main, a file is a script: ec_run_main runs its top-level code
     * and exits with 0. */
    const char *src = "int helper() { return 1; }\n"
                      "print(\"top %d\", helper());\n";
    Sink out;
    ec_State *S = new_with_sink(&out, 0);
    ec_Module *m = NULL;
    size_t n = 0;
    int code = -1;
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "lib.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_STR(out.buf, ""); /* loading runs nothing */
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 0);
    EC_CHECK_STR(out.buf, "top 1\n");
    (void)ec_diagnostics(S, &n);
    EC_CHECK_EQ_I((int)n, 0);
    ec_free(S);
}

EC_TEST(api_init_module) {
    /* Top-level code runs once: at ec_init_module, before main, or before
     * the first ec_call, whichever comes first. */
    const char *src = "int count = 0;\n"
                      "print(\"init\");\n"
                      "count = 41;\n"
                      "export int next() { count++; return count; }\n"
                      "int main() { print(\"main %d\", next()); return 3; }\n";
    Sink out;
    ec_State *S = new_with_sink(&out, 0);
    ec_Module *m = NULL;
    int code = 0;
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "init.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_STR(out.buf, "");
    EC_CHECK_EQ_I(ec_init_module(S, m), EC_OK);
    EC_CHECK_STR(out.buf, "init\n");
    EC_CHECK_EQ_I(ec_init_module(S, m), EC_OK);
    EC_CHECK_STR(out.buf, "init\n");
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 3);
    EC_CHECK_STR(out.buf, "init\nmain 42\n");
    EC_CHECK_EQ_I(ec_call(S, m, "next", 0), EC_OK);
    EC_CHECK_EQ_I((int)ec_to_int(S, -1), 43);
    EC_CHECK_EQ_I(ec_init_module(NULL, m), EC_ERR_ARG);
    ec_free(S);
}

EC_TEST(api_top_level_error) {
    /* An uncaught error in top-level code stops the program like one in
     * main, and its trace names the top level. */
    const char *src = "int xs[..];\n"
                      "print(\"%d\", xs[3]);\n";
    Sink out;
    ec_State *S = new_with_sink(&out, 0);
    ec_Module *m = NULL;
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "bad.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, NULL), EC_ERR_RUNTIME);
    EC_CHECK(strstr(out.buf, "at <top level> (bad.ec:2:") != NULL);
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

/* ---- embedding ------------------------------------------------------------ */

static int has_diag(const ec_State *S, const char *needle) {
    size_t n = 0, i;
    const ec_Diagnostic *d = ec_diagnostics(S, &n);
    for (i = 0; i < n; i++)
        if (strstr(d[i].message, needle)) return 1;
    return 0;
}

static ec_Status nat_add(ec_State *S, void *ud) {
    (void)ud;
    return ec_push_int(S, ec_to_int(S, 0) + ec_to_int(S, 1));
}

static ec_Status nat_greet(ec_State *S, void *ud) {
    char buf[64];
    size_t len = 0;
    const char *who = ec_to_string(S, 0, &len);
    (void)ud;
    snprintf(buf, sizeof buf, "hello, %s (%u)", who, (unsigned)len);
    return ec_push_cstring(S, buf);
}

static ec_Status nat_note(ec_State *S, void *ud) {
    Sink *out = (Sink *)ud;
    sink_write(out, "note:", 5);
    sink_write(out, ec_to_string(S, 0, NULL), strlen(ec_to_string(S, 0, NULL)));
    sink_write(out, "\n", 1);
    return EC_OK;
}

static ec_Status nat_half(ec_State *S, void *ud) {
    (void)ud;
    return ec_push_double(S, (double)ec_to_int(S, 0) / 2.0);
}

static ec_Status nat_is_big(ec_State *S, void *ud) {
    (void)ud;
    return ec_push_bool(S, ec_to_double(S, 0) > 100.0);
}

EC_TEST(api_native_functions) {
    const char *src = "int main() {\n"
                      "    note(greet(\"ann\"));\n"
                      "    print(\"%d %g %d\", add(40, 2), half(5), (int)is_big(1e3));\n"
                      "    return add(1, 2);\n"
                      "}\n";
    Sink out;
    ec_State *S = new_with_sink(&out, 0);
    ec_Module *m = NULL;
    int code = 0;
    if (!S) return;
    EC_CHECK_EQ_I(ec_register_native(S, "int add(int a, int b)", nat_add, NULL), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "string greet(const string who)", nat_greet, NULL), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "void note(string s)", nat_note, &out), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "double half(long x)", nat_half, NULL), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "bool is_big(float x)", nat_is_big, NULL), EC_OK);
    EC_CHECK_EQ_I(ec_load(S, "natives.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 3);
    EC_CHECK_STR(out.buf, "note:hello, ann (3)\n42 2.5 1\n");
    EC_CHECK_EQ_I(ec_get_top(S), 0);
    ec_free(S);
}

EC_TEST(api_native_bad_prototypes) {
    ec_State *S = ec_new(NULL);
    if (!S) return;
    EC_CHECK_EQ_I(ec_register_native(S, "int f(int *p)", nat_add, NULL), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "parameter 'p' of native function 'f' has type 'int *', which cannot be passed between C and EasyC"));
    EC_CHECK_EQ_I(ec_register_native(S, "int g(int xs[])", nat_add, NULL), EC_ERR_ARG);
    EC_CHECK_EQ_I(ec_register_native(S, "int *h()", nat_add, NULL), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "native function 'h' returns 'int *', which cannot be passed"));
    EC_CHECK_EQ_I(ec_register_native(S, "Player p()", nat_add, NULL), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "unknown type name 'Player'"));
    EC_CHECK_EQ_I(ec_register_native(S, "int print(int x)", nat_add, NULL), EC_ERR_ARG);
    EC_CHECK_EQ_I(ec_register_native(S, "double sqrt(double x)", nat_add, NULL), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "'sqrt' is a built-in name"));
    EC_CHECK_EQ_I(ec_register_native(S, "int main()", nat_add, NULL), EC_ERR_ARG);
    EC_CHECK_EQ_I(ec_register_native(S, "int add(int a, int b)", nat_add, NULL), EC_OK);
    EC_CHECK_EQ_I(ec_register_native(S, "int add(int a)", nat_add, NULL), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "'add' is already declared by the host application"));
    EC_CHECK_EQ_I(ec_register_native(S, "this is not C", nat_add, NULL), EC_ERR_ARG);
    EC_CHECK_EQ_I(ec_register_native(S, "int x;", nat_add, NULL), EC_ERR_ARG);
    EC_CHECK_EQ_I(ec_register_native(S, NULL, nat_add, NULL), EC_ERR_ARG);
    EC_CHECK_EQ_I(ec_register_native(S, "int ok()", NULL, NULL), EC_ERR_ARG);
    ec_free(S);
}

EC_TEST(api_native_calls_are_type_checked) {
    const char *bad_arg = "int main() { return add(\"x\", 1); }\n";
    const char *redefine = "int add(int a, int b) { return a; }\nint main() { return 0; }\n";
    ec_State *S = ec_new(NULL);
    ec_Module *m = NULL;
    if (!S) return;
    EC_CHECK_EQ_I(ec_register_native(S, "int add(int a, int b)", nat_add, NULL), EC_OK);
    EC_CHECK_EQ_I(ec_load(S, "a.ec", bad_arg, strlen(bad_arg), &m), EC_ERR_LOAD);
    EC_CHECK(has_diag(S, "cannot convert"));
    ec_clear_diagnostics(S);
    EC_CHECK_EQ_I(ec_load(S, "b.ec", redefine, strlen(redefine), &m), EC_ERR_LOAD);
    EC_CHECK(has_diag(S, "'add' is provided by the host application and cannot be redefined"));
    ec_free(S);
}

static ec_Status nat_check_age(ec_State *S, void *ud) {
    int64_t age = ec_to_int(S, 0);
    (void)ud;
    if (age < 0) return ec_throw(S, 7, "age %lld is negative", (long long)age);
    return ec_push_int(S, age);
}

EC_TEST(api_native_throw) {
    const char *src = "int main() {\n"
                      "    try {\n"
                      "        check_age(-3);\n"
                      "    } catch (error e) {\n"
                      "        print(\"%s/%d\", e.message, e.code);\n"
                      "    }\n"
                      "    return check_age(-4);\n"
                      "}\n";
    Sink out;
    ec_State *S = new_with_sink(&out, 0);
    ec_Module *m = NULL;
    const ec_ErrorInfo *e;
    if (!S) return;
    EC_CHECK_EQ_I(ec_register_native(S, "int check_age(int age)", nat_check_age, NULL), EC_OK);
    EC_CHECK_EQ_I(ec_load(S, "throw.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK(ec_last_error(S) == NULL);
    EC_CHECK_EQ_I(ec_run_main(S, m, NULL), EC_ERR_RUNTIME);
    EC_CHECK(strstr(out.buf, "age -3 is negative/7\n") == out.buf);
    e = ec_last_error(S);
    EC_CHECK(e != NULL);
    if (e) {
        EC_CHECK_EQ_I(e->status, EC_ERR_RUNTIME);
        EC_CHECK_STR(e->message, "age -4 is negative");
        EC_CHECK_EQ_I(e->code, 7);
        EC_CHECK_STR(e->file, "throw.ec");
        EC_CHECK_EQ_U(e->line, 7);
        EC_CHECK(strstr(e->trace, "at main (throw.ec:7:") != NULL);
    }
    ec_free(S);
}

static ec_Status nat_byte_300(ec_State *S, void *ud) {
    (void)ud;
    return ec_push_int(S, 300);
}
static ec_Status nat_wrong_type(ec_State *S, void *ud) {
    (void)ud;
    return ec_push_cstring(S, "nope");
}
static ec_Status nat_no_result(ec_State *S, void *ud) {
    (void)S;
    (void)ud;
    return EC_OK;
}
static ec_Status nat_bad_status(ec_State *S, void *ud) {
    (void)S;
    (void)ud;
    return EC_ERR_LIMIT;
}

static void expect_run_error(ectest_ctx *t, const char *proto, ec_NativeFn fn,
                             const char *call, const char *message) {
    char src[200];
    ec_State *S = ec_new(NULL);
    ec_Module *m = NULL;
    const ec_ErrorInfo *e;
    if (!S) return;
    snprintf(src, sizeof src, "int main() { %s; return 0; }\n", call);
    EC_CHECK_EQ_I(ec_register_native(S, proto, fn, NULL), EC_OK);
    EC_CHECK_EQ_I(ec_load(S, "r.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, NULL), EC_ERR_RUNTIME);
    e = ec_last_error(S);
    EC_CHECK(e != NULL);
    if (e) EC_CHECK_STR(e->message, message);
    ec_free(S);
}

EC_TEST(api_native_bad_results) {
    expect_run_error(t, "byte b()", nat_byte_300, "b()",
                     "native function 'b' returned 300, which does not fit in its result type "
                     "'byte'");
    expect_run_error(t, "int w()", nat_wrong_type, "w()",
                     "native function 'w' returned a string, but it is declared to return 'int'");
    expect_run_error(t, "int n()", nat_no_result, "n()", "native function 'n' did not push a result");
    expect_run_error(t, "void s()", nat_bad_status, "s()",
                     "native function 's' failed (EC_ERR_LIMIT)");
}

static ec_Status nat_reenter(ec_State *S, void *ud) {
    ec_Status st = ec_call(S, *(ec_Module **)ud, "f", 0);
    if (st != EC_OK) return st;
    return ec_push_int(S, ec_to_int(S, -1) + 1);
}

/* A native can call back into the script that called it. */
EC_TEST(api_native_reenter) {
    const char *src = "int g = 40;\n"
                      "export int f() { g++; return g; }\n"
                      "int main() { return reenter() + g; }\n";
    ec_State *S = ec_new(NULL);
    ec_Module *m = NULL;
    int code = 0;
    if (!S) return;
    EC_CHECK_EQ_I(ec_register_native(S, "int reenter()", nat_reenter, &m), EC_OK);
    EC_CHECK_EQ_I(ec_load(S, "re.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 42 + 41);
    EC_CHECK(ec_last_error(S) == NULL);
    ec_free(S);
}

EC_TEST(api_call_exported) {
    const char *src = "int calls;\n"
                      "struct P { int x; };\n"
                      "export int add3(int a, long b, byte c) { calls++; return a + (int)b + c; }\n"
                      "export string shout(string s) { return string_to_upper(s) + \"!\"; }\n"
                      "export double avg(float a, double b) { return ((double)a + b) / 2.0; }\n"
                      "export bool is_even(ulong x) { return x % 2 == 0; }\n"
                      "export char next(char c) { return (char)((int)c + 1); }\n"
                      "export void bump() { calls += 10; }\n"
                      "export int count() { return calls; }\n"
                      "int secret() { return 1; }\n"
                      "export int takes(P p) { return p.x; }\n"
                      "int main() { return 0; }\n";
    ec_State *S = ec_new(NULL);
    ec_Module *m = NULL;
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "call.ec", src, strlen(src), &m), EC_OK);

    ec_push_int(S, 1);
    ec_push_int(S, 2);
    ec_push_int(S, 3);
    EC_CHECK_EQ_I(ec_call(S, m, "add3", 3), EC_OK);
    EC_CHECK_EQ_I(ec_get_top(S), 1);
    EC_CHECK_EQ_I(ec_type_of(S, -1), EC_TYPE_INT);
    EC_CHECK_EQ_I((int)ec_to_int(S, -1), 6);
    ec_pop(S, 1);

    ec_push_cstring(S, "hey");
    EC_CHECK_EQ_I(ec_call(S, m, "shout", 1), EC_OK);
    EC_CHECK_STR(ec_to_string(S, -1, NULL), "HEY!");
    ec_pop(S, 1);

    ec_push_double(S, 1.5);
    ec_push_int(S, 2); /* an int is accepted for a double */
    EC_CHECK_EQ_I(ec_call(S, m, "avg", 2), EC_OK);
    EC_CHECK(ec_to_double(S, -1) == 1.75);
    ec_pop(S, 1);

    ec_push_int(S, -2); /* ulong: the bit pattern of -2 is even */
    EC_CHECK_EQ_I(ec_call(S, m, "is_even", 1), EC_OK);
    EC_CHECK_EQ_I(ec_type_of(S, -1), EC_TYPE_BOOL);
    EC_CHECK(ec_to_bool(S, -1));
    ec_pop(S, 1);

    ec_push_int(S, 'a');
    EC_CHECK_EQ_I(ec_call(S, m, "next", 1), EC_OK);
    EC_CHECK_EQ_I((int)ec_to_int(S, -1), 'b');
    ec_pop(S, 1);

    EC_CHECK_EQ_I(ec_call(S, m, "bump", 0), EC_OK);
    EC_CHECK_EQ_I(ec_get_top(S), 0); /* void: nothing pushed */
    EC_CHECK_EQ_I(ec_call(S, m, "count", 0), EC_OK);
    EC_CHECK_EQ_I((int)ec_to_int(S, -1), 11); /* globals persist between calls */
    ec_pop(S, 1);

    /* errors: the arguments are popped and nothing is pushed */
    EC_CHECK_EQ_I(ec_call(S, m, "secret", 0), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "function 'secret' is not exported"));
    EC_CHECK_EQ_I(ec_call(S, m, "missing", 0), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "module has no function named 'missing'"));
    ec_push_int(S, 1);
    EC_CHECK_EQ_I(ec_call(S, m, "takes", 1), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "function 'takes' cannot be called from C"));
    EC_CHECK_EQ_I(ec_get_top(S), 0);
    ec_push_int(S, 1);
    EC_CHECK_EQ_I(ec_call(S, m, "add3", 1), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "'add3' expects 3 arguments but 1 was given"));
    ec_push_int(S, 1);
    ec_push_cstring(S, "two");
    ec_push_int(S, 3);
    EC_CHECK_EQ_I(ec_call(S, m, "add3", 3), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "argument 2 of 'add3' must be 'long', not a string"));
    ec_push_int(S, 1);
    ec_push_int(S, 2);
    ec_push_int(S, 256);
    EC_CHECK_EQ_I(ec_call(S, m, "add3", 3), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "argument 3 of 'add3' is 256, which does not fit in 'byte'"));
    EC_CHECK_EQ_I(ec_get_top(S), 0);
    EC_CHECK_EQ_I(ec_call(S, m, "count", 2), EC_ERR_ARG);
    EC_CHECK_EQ_I(ec_call(NULL, m, "count", 0), EC_ERR_ARG);
    ec_free(S);
}

/* ec_call finds every function of a module with many functions (its name
 * index has collisions), and never the global initializers. */
EC_TEST(api_call_many_functions) {
    char *src = (char *)malloc(300 * 64);
    char name[16];
    size_t len = 0;
    int i;
    ec_State *S = ec_new(NULL);
    ec_Module *m = NULL;
    if (!S || !src) {
        free(src);
        ec_free(S);
        return;
    }
    len += (size_t)sprintf(src + len, "int g = 1;\n");
    for (i = 0; i < 300; i++)
        len += (size_t)sprintf(src + len, "%sint f%d() { return %d; }\n",
                               i % 3 ? "export " : "", i, i);
    EC_CHECK_EQ_I(ec_load(S, "many.ec", src, len, &m), EC_OK);
    for (i = 0; i < 300; i++) {
        sprintf(name, "f%d", i);
        if (i % 3) {
            EC_CHECK_EQ_I(ec_call(S, m, name, 0), EC_OK);
            EC_CHECK_EQ_I((int)ec_to_int(S, -1), i);
            ec_pop(S, 1);
        } else {
            EC_CHECK_EQ_I(ec_call(S, m, name, 0), EC_ERR_ARG);
            EC_CHECK(has_diag(S, "is not exported"));
        }
    }
    EC_CHECK_EQ_I(ec_call(S, m, "f300", 0), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "module has no function named 'f300'"));
    EC_CHECK_EQ_I(ec_call(S, m, "<top level>", 0), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "module has no function named '<top level>'"));
    EC_CHECK_EQ_I(ec_call(S, m, "", 0), EC_ERR_ARG);
    EC_CHECK_EQ_I(ec_get_top(S), 0);
    free(src);
    ec_free(S);
}

EC_TEST(api_call_runtime_error) {
    const char *src = "export int div(int a, int b) {\n"
                      "    return a / b;\n"
                      "}\n"
                      "export void fail() { throw error{\"custom\", 5}; }\n";
    Sink out;
    ec_State *S = new_with_sink(&out, 0);
    ec_Module *m = NULL;
    const ec_ErrorInfo *e;
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "div.ec", src, strlen(src), &m), EC_OK);
    ec_push_int(S, 1);
    ec_push_int(S, 0);
    EC_CHECK_EQ_I(ec_call(S, m, "div", 2), EC_ERR_RUNTIME);
    EC_CHECK_EQ_I(ec_get_top(S), 0);
    e = ec_last_error(S);
    EC_CHECK(e != NULL);
    if (e) {
        EC_CHECK_STR(e->message, "division by zero");
        EC_CHECK_EQ_I(e->code, -1);
        EC_CHECK_EQ_U(e->line, 2);
        EC_CHECK_STR(e->trace, "    at div (div.ec:2:12)\n");
    }
    EC_CHECK_EQ_I(ec_call(S, m, "fail", 0), EC_ERR_RUNTIME);
    e = ec_last_error(S);
    EC_CHECK(e != NULL && e->code == 5 && strcmp(e->message, "custom") == 0);
    /* a later successful call clears it */
    ec_push_int(S, 6);
    ec_push_int(S, 3);
    EC_CHECK_EQ_I(ec_call(S, m, "div", 2), EC_OK);
    EC_CHECK(ec_last_error(S) == NULL);
    ec_free(S);
}

typedef struct FakeFile {
    const char *path;
    const char *text;
} FakeFile;

static int fake_read(void *ud, const char *path, char **data, size_t *len) {
    const FakeFile *f;
    for (f = (const FakeFile *)ud; f->path; f++) {
        if (strcmp(f->path, path) == 0) {
            *len = strlen(f->text);
            *data = (char *)malloc(*len + 1);
            if (!*data) return -1;
            memcpy(*data, f->text, *len + 1);
            return 0;
        }
    }
    return -1;
}

static int fake_frees;
static void fake_free(void *ud, char *data, size_t len) {
    (void)ud;
    (void)len;
    fake_frees++;
    free(data);
}

EC_TEST(api_load_file) {
    static const FakeFile files[] = {{"game/main.ec", "int main() { return 9; }\n"},
                                     {"bad.ec", "int main() { return x; }\n"},
                                     {NULL, NULL}};
    ec_Config cfg;
    ec_State *S;
    ec_Module *m = NULL;
    int code = 0;
    ec_config_init(&cfg);
    cfg.read_file = fake_read;
    cfg.free_file = fake_free;
    cfg.file_ud = (void *)files;
    fake_frees = 0;
    S = ec_new(&cfg);
    if (!S) return;
    EC_CHECK_EQ_I(ec_load_file(S, "game/main.ec", &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 9);
    EC_CHECK_EQ_I(ec_load_file(S, "missing.ec", &m), EC_ERR_LOAD);
    EC_CHECK(m == NULL);
    EC_CHECK(has_diag(S, "cannot read 'missing.ec'"));
    EC_CHECK_EQ_I(ec_load_file(S, "bad.ec", &m), EC_ERR_LOAD);
    EC_CHECK(has_diag(S, "undeclared identifier 'x'"));
    EC_CHECK_EQ_I(fake_frees, 2);
    ec_free(S);

    S = ec_new(NULL); /* no read_file callback */
    if (!S) return;
    EC_CHECK_EQ_I(ec_load_file(S, "game/main.ec", &m), EC_ERR_LOAD);
    EC_CHECK(has_diag(S, "file access is disabled"));
    EC_CHECK_EQ_I(ec_load_file(S, NULL, &m), EC_ERR_ARG);
    ec_free(S);
}

/* Imports go through read_file: next to the importing file, then the search
 * paths. */
EC_TEST(api_imports_virtual_files) {
    static const FakeFile files[] = {
        {"game/main.ec", "import \"util\";\nimport \"shapes/box\";\n"
                         "int main() { return twice(box_area(Box{ .w = 2, .h = 3 })); }\n"},
        {"lib/util.ec", "export int twice(int v) { return v * 2; }\n"},
        {"game/shapes/box.ec", "export struct Box { int w; int h; };\n"
                               "export int box_area(Box b) { return b.w * b.h; }\n"},
        {"game/bad.ec", "import \"nowhere\";\nint main() { return 0; }\n"},
        {NULL, NULL}};
    static const char *const search[] = {"lib"};
    ec_Config cfg;
    ec_State *S;
    ec_Module *m = NULL;
    int code = 0;
    ec_config_init(&cfg);
    cfg.read_file = fake_read;
    cfg.free_file = fake_free;
    cfg.file_ud = (void *)files;
    cfg.search_paths = search;
    cfg.nsearch_paths = 1;
    fake_frees = 0;
    S = ec_new(&cfg);
    if (!S) return;
    EC_CHECK_EQ_I(ec_load_file(S, "game/main.ec", &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 12);
    EC_CHECK_EQ_I(fake_frees, 3);

    EC_CHECK_EQ_I(ec_load_file(S, "game/bad.ec", &m), EC_ERR_LOAD);
    EC_CHECK(has_diag(S, "cannot find imported file 'nowhere' (looked for 'game/nowhere.ec', "
                         "'lib/nowhere.ec')"));
    ec_free(S);

    /* Without read_file, imports fail clearly. */
    S = ec_new(NULL);
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "x.ec", "import \"y\";\n", 11, &m), EC_ERR_LOAD);
    EC_CHECK(has_diag(S, "cannot import 'y': file access is disabled"));
    ec_free(S);
}

/* A file imported by several loads is loaded once: its globals are shared,
 * its initializers run once, and the host can call exports of any loaded
 * file through the module that exports them. */
EC_TEST(api_imports_shared_between_loads) {
    static const FakeFile files[] = {
        {"counter.ec", "export int count = 0;\n"
                       "export int bump() { count++; return count; }\n"},
        {NULL, NULL}};
    const char *a = "import \"counter\";\nexport int a_bump() { return bump(); }\n";
    const char *b = "import \"counter\";\nexport int b_count() { return count; }\n"
                    "export int b_bump() { return bump(); }\n";
    ec_Config cfg;
    ec_State *S;
    ec_Module *ma = NULL, *mb = NULL;
    ec_config_init(&cfg);
    cfg.read_file = fake_read;
    cfg.free_file = fake_free;
    cfg.file_ud = (void *)files;
    fake_frees = 0;
    S = ec_new(&cfg);
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "a.ec", a, strlen(a), &ma), EC_OK);
    EC_CHECK_EQ_I(ec_call(S, ma, "a_bump", 0), EC_OK);
    EC_CHECK_EQ_I(ec_call(S, ma, "a_bump", 0), EC_OK);
    ec_pop(S, 2);
    /* counter.ec is not read again: b.ec uses the loaded module. */
    EC_CHECK_EQ_I(ec_load(S, "b.ec", b, strlen(b), &mb), EC_OK);
    EC_CHECK_EQ_I(fake_frees, 1);
    EC_CHECK_EQ_I(ec_call(S, mb, "b_count", 0), EC_OK);
    EC_CHECK_EQ_I(ec_to_int(S, -1), 2);
    EC_CHECK_EQ_I(ec_call(S, mb, "b_bump", 0), EC_OK);
    EC_CHECK_EQ_I(ec_to_int(S, -1), 3);
    EC_CHECK_EQ_I(ec_call(S, ma, "a_bump", 0), EC_OK);
    EC_CHECK_EQ_I(ec_to_int(S, -1), 4);
    ec_pop(S, 3);
    ec_collect_garbage(S);
    EC_CHECK_EQ_I(ec_call(S, mb, "b_count", 0), EC_OK);
    EC_CHECK_EQ_I(ec_to_int(S, -1), 4);
    ec_free(S);
}

/* A failed initializer runs again on the next call, imported files too. */
static int attempts;
static ec_Status nat_attempt(ec_State *S, void *ud) {
    (void)ud;
    return ec_push_int(S, ++attempts);
}

EC_TEST(api_imports_failed_init_retries) {
    static const FakeFile files[] = {
        {"cfg.ec", "export int ready = check();\n"
                   "int check() { int n = attempt(); if (n < 2) throw error{ \"not yet\", 1 };"
                   " return n; }\n"},
        {NULL, NULL}};
    const char *src = "import \"cfg\";\nint mine = ready * 10;\n"
                      "export int get() { return mine + attempt(); }\n";
    ec_Config cfg;
    ec_State *S;
    ec_Module *m = NULL;
    ec_config_init(&cfg);
    cfg.read_file = fake_read;
    cfg.free_file = fake_free;
    cfg.file_ud = (void *)files;
    attempts = 0;
    S = ec_new(&cfg);
    if (!S) return;
    EC_CHECK_EQ_I(ec_register_native(S, "int attempt()", nat_attempt, NULL), EC_OK);
    EC_CHECK_EQ_I(ec_load(S, "main.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_I(ec_call(S, m, "get", 0), EC_ERR_RUNTIME);
    EC_CHECK(has_diag(S, "not yet"));
    EC_CHECK_EQ_I(ec_call(S, m, "get", 0), EC_OK);
    EC_CHECK_EQ_I(ec_to_int(S, -1), 23);
    EC_CHECK_EQ_I(ec_call(S, m, "get", 0), EC_OK); /* initializers ran once */
    EC_CHECK_EQ_I(ec_to_int(S, -1), 24);
    ec_free(S);
}

/* ---- REPL sessions ---- */

typedef struct EvalOut {
    ec_Status st;
    char      text[512]; /* "VALUE : TYPE", or "" */
} EvalOut;

static EvalOut eval(ec_Session *sess, const char *src) {
    EvalOut o;
    ec_EvalResult r;
    o.st = ec_session_eval(sess, src, strlen(src), &r);
    o.text[0] = '\0';
    if (o.st == EC_OK && r.has_value)
        snprintf(o.text, sizeof o.text, "%.*s : %s", (int)r.value_len, r.value, r.type);
    return o;
}

#define EVAL_IS(sess, src, want)                                                          \
    do {                                                                                  \
        EvalOut o_ = eval((sess), (src));                                                 \
        EC_CHECK_EQ_I(o_.st, EC_OK);                                                      \
        EC_CHECK_STR(o_.text, (want));                                                    \
    } while (0)

EC_TEST(api_session_values) {
    ec_State *S = ec_new(NULL);
    ec_Session *sess;
    if (!S) return;
    sess = ec_session_new(S);
    EC_CHECK(sess != NULL);
    if (!sess) {
        ec_free(S);
        return;
    }
    EVAL_IS(sess, "1 + 2", "3 : int");
    EVAL_IS(sess, "2.5 * 2;", "5.0 : double");
    EVAL_IS(sess, "\"tab\\there \\\"q\\\"\"", "\"tab\\there \\\"q\\\"\" : string");
    EVAL_IS(sess, "'x'", "'x' : char");
    EVAL_IS(sess, "1 < 2", "true : bool");
    EVAL_IS(sess, "(byte)200", "200 : byte");
    EVAL_IS(sess, "struct V { int x; double y; };", "");
    EVAL_IS(sess, "struct Line { V a; V b; string name; };", "");
    EVAL_IS(sess, "Line l = { .a = { .x = 1 }, .b = { .y = 2.5 }, .name = \"L\" };", "");
    EVAL_IS(sess, "l",
            "Line{ .a = V{ .x = 1, .y = 0.0 }, .b = V{ .x = 0, .y = 2.5 }, .name = \"L\" } : Line");
    EVAL_IS(sess, "int fixed[3] = {1, 2, 3};", "");
    EVAL_IS(sess, "fixed", "{1, 2, 3} : int[3]");
    EVAL_IS(sess, "fixed[1:]", "{2, 3} : int[]");
    EVAL_IS(sess, "int dyn[..];", "");
    EVAL_IS(sess, "array_push(dyn, 7); array_push(dyn, 8);", "");
    EVAL_IS(sess, "dyn", "{7, 8} : int[..]");
    EVAL_IS(sess, "enum Color { RED, GREEN = 5 };", "");
    EVAL_IS(sess, "GREEN", "GREEN : Color");
    EVAL_IS(sess, "struct Node { int v; Node *next; };", "");
    EVAL_IS(sess, "Node *n = new Node{ .v = 1, .next = new Node{ .v = 2 } };", "");
    EVAL_IS(sess, "n", "&Node{ .v = 1, .next = &Node{ .v = 2, .next = NULL } } : Node *");
    EVAL_IS(sess, "n->next->next = n;", ""); /* assignments show nothing; cycles are cut */
    {
        EvalOut o = eval(sess, "n");
        EC_CHECK_EQ_I(o.st, EC_OK);
        EC_CHECK(strstr(o.text, "&...") != NULL);
    }
    EVAL_IS(sess, "typedef int (*Op)(int);", "");
    EVAL_IS(sess, "Op op = NULL;", "");
    EVAL_IS(sess, "op", "NULL : int (*)(int)");
    EVAL_IS(sess, "int twice(int v) { return 2 * v; }", "");
    EVAL_IS(sess, "op = twice;", "");
    EVAL_IS(sess, "op", "&twice : int (*)(int)");
    EVAL_IS(sess, "void nothing() {}", "");
    EVAL_IS(sess, "nothing()", "");
    ec_session_free(sess);
    ec_free(S);
}

EC_TEST(api_session_layers) {
    ec_State *S = ec_new(NULL);
    ec_Session *sess;
    char type[64];
    if (!S) return;
    sess = ec_session_new(S);
    if (!sess) {
        ec_free(S);
        return;
    }
    /* Declarations persist; statements run; later declarations hide earlier ones. */
    EVAL_IS(sess, "int x = 40;", "");
    EVAL_IS(sess, "x += 2;", "");
    EVAL_IS(sess, "x", "42 : int");
    EVAL_IS(sess, "int f() { return x; }", "");
    EVAL_IS(sess, "string x = \"now a string\";", "");
    EVAL_IS(sess, "x", "\"now a string\" : string");
    EVAL_IS(sess, "f()", "42 : int"); /* f keeps the x it was compiled with */
    EVAL_IS(sess, "for (int i = 0; i < 3; i++) { if (i == 2) print(\"two\"); }", "");

    /* Unfinished input. */
    EC_CHECK_EQ_I(eval(sess, "int g() {").st, EC_INCOMPLETE);
    EC_CHECK_EQ_I(eval(sess, "1 +").st, EC_INCOMPLETE);
    EC_CHECK_EQ_I(eval(sess, "\"open").st, EC_INCOMPLETE);
    EC_CHECK_EQ_I(eval(sess, "/* note").st, EC_INCOMPLETE);
    EC_CHECK_EQ_I(eval(sess, "f(1,").st, EC_INCOMPLETE);
    EVAL_IS(sess, "int g() {\n    return 7;\n}", "");
    EVAL_IS(sess, "g()", "7 : int");
    EVAL_IS(sess, "   ", "");

    /* Errors: numbered from the input's first line, and nothing is kept. */
    ec_clear_diagnostics(S);
    EC_CHECK_EQ_I(eval(sess, "int y = 1;\nint z = y + \"s\";").st, EC_ERR_LOAD);
    {
        size_t n = 0;
        const ec_Diagnostic *d = ec_diagnostics(S, &n);
        EC_CHECK(n >= 1);
        if (n >= 1) {
            EC_CHECK_EQ_I(d[0].line, 2);
            EC_CHECK(strncmp(d[0].file, "<input:", 7) == 0);
        }
    }
    EC_CHECK_EQ_I(eval(sess, "y").st, EC_ERR_LOAD);
    EC_CHECK(has_diag(S, "undeclared identifier 'y'"));
    /* A declaration whose initializer fails is dropped. */
    EC_CHECK_EQ_I(eval(sess, "int zero = 0;").st, EC_OK);
    EC_CHECK_EQ_I(eval(sess, "int bad = 1 / zero;").st, EC_ERR_RUNTIME);
    EC_CHECK_EQ_I(eval(sess, "bad").st, EC_ERR_LOAD);
    EVAL_IS(sess, "zero + 1", "1 : int");
    EC_CHECK_EQ_I(eval(sess, "1 / zero").st, EC_ERR_RUNTIME);
    /* Traces show an input as "<input>", not as the function it runs in. */
    {
        const ec_ErrorInfo *e = ec_last_error(S);
        EC_CHECK(e != NULL);
        if (e) {
            EC_CHECK(strncmp(e->trace, "    at <input> (<input:", 23) == 0);
            EC_CHECK(strstr(e->trace, "__repl") == NULL);
        }
    }
    EC_CHECK_EQ_I(eval(sess, "int half(int n) { return n / zero; }").st, EC_OK);
    EC_CHECK_EQ_I(eval(sess, "half(4);").st, EC_ERR_RUNTIME);
    {
        const ec_ErrorInfo *e = ec_last_error(S);
        EC_CHECK(e != NULL);
        if (e) {
            EC_CHECK(strncmp(e->trace, "    at half (<input:", 20) == 0);
            EC_CHECK(strstr(e->trace, "\n    at <input> (<input:") != NULL);
            EC_CHECK(strstr(e->trace, "__repl") == NULL);
        }
    }

    /* A slice or pointer whose elements are gone is not read. */
    EVAL_IS(sess, "int shrink[..];", "");
    EC_CHECK_EQ_I(eval(sess, "array_push(shrink, 1); array_push(shrink, 2);").st, EC_OK);
    EVAL_IS(sess, "int view[] = shrink[0:2];", "");
    EVAL_IS(sess, "int *second = &shrink[1];", "");
    EVAL_IS(sess, "view", "{1, 2} : int[]");
    EVAL_IS(sess, "second", "&2 : int *");
    EC_CHECK_EQ_I(eval(sess, "array_clear(shrink);").st, EC_OK);
    EVAL_IS(sess, "view", "<no longer exists> : int[]");
    EVAL_IS(sess, "second", "<no longer exists> : int *");
    EVAL_IS(sess, "view[0:0]", "{} : int[]");
    /* Bytes show as hexadecimal. */
    EVAL_IS(sess, "to_bytes((uint16)258)", "<02 01> : Bytes");
    EVAL_IS(sess, "Bytes nothing;", "");
    EVAL_IS(sess, "nothing", "<> : Bytes");
    /* Maps show their entries in insertion order. */
    EVAL_IS(sess, "int ages[string];", "");
    EVAL_IS(sess, "ages", "{} : int[string]");
    EC_CHECK_EQ_I(eval(sess, "ages[\"bob\"] = 42; ages[\"ann\"] = 7;").st, EC_OK);
    EVAL_IS(sess, "ages", "{\"bob\": 42, \"ann\": 7} : int[string]");
    EVAL_IS(sess, "enum Side { LEFT, RIGHT };", "");
    EVAL_IS(sess, "bool sides[Side];", "");
    EC_CHECK_EQ_I(eval(sess, "sides[RIGHT] = true;").st, EC_OK);
    EVAL_IS(sess, "sides", "{RIGHT: true} : bool[Side]");
    EVAL_IS(sess, "ages[\"ann\"]", "7 : int");
    EC_CHECK_EQ_I(eval(sess, "ages[\"zed\"]").st, EC_ERR_RUNTIME);
    /* Arenas, and arena memory after a reset. */
    EVAL_IS(sess, "Arena *ar = arena_create(0);", "");
    EVAL_IS(sess, "ar", "<Arena> : Arena *");
    EVAL_IS(sess, "int *cell = new(ar) int;", "");
    EC_CHECK_EQ_I(eval(sess, "*cell = 4;").st, EC_OK);
    EVAL_IS(sess, "cell", "&4 : int *");
    EC_CHECK_EQ_I(eval(sess, "arena_reset(ar);").st, EC_OK);
    EVAL_IS(sess, "cell", "<no longer exists> : int *");

    /* :type does not evaluate. */
    EC_CHECK_EQ_I(ec_session_type(sess, "(double)g()", 11, type, sizeof type), EC_OK);
    EC_CHECK_STR(type, "double");
    EC_CHECK_EQ_I(ec_session_type(sess, "nope", 4, type, sizeof type), EC_ERR_LOAD);

    /* The REPL helpers are not visible to ordinary scripts. */
    {
        ec_Module *m = NULL;
        const char *src = "int main() { print(__repl_show(1)); return 0; }";
        EC_CHECK_EQ_I(ec_load(S, "plain.ec", src, strlen(src), &m), EC_ERR_LOAD);
        EC_CHECK(has_diag(S, "undeclared identifier '__repl_show'"));
    }

    ec_session_reset(sess);
    EC_CHECK_EQ_I(eval(sess, "g()").st, EC_ERR_LOAD);
    EVAL_IS(sess, "int g = 3;", ""); /* a fresh start */
    EVAL_IS(sess, "g", "3 : int");
    ec_session_free(sess);
    ec_free(S);
}

EC_TEST(api_session_imports_and_load) {
    static const FakeFile files[] = {
        {"lib/shapes.ec", "export struct Box { int w; int h; };\n"
                          "export int area(Box b) { return b.w * b.h; }\n"
                          "int hidden() { return 1; }\n"},
        {"tools.ec", "import \"lib/shapes\";\n"
                     "int helper(int v) { return v + 1; }\n"
                     "int loaded = helper(41);\n"
                     "int main() { print(\"main must not run\"); return 0; }\n"},
        {NULL, NULL}};
    ec_Config cfg;
    ec_State *S;
    ec_Session *sess;
    ec_config_init(&cfg);
    cfg.read_file = fake_read;
    cfg.free_file = fake_free;
    cfg.file_ud = (void *)files;
    S = ec_new(&cfg);
    if (!S) return;
    sess = ec_session_new(S);
    if (!sess) {
        ec_free(S);
        return;
    }
    EVAL_IS(sess, "import \"lib/shapes\";", "");
    EVAL_IS(sess, "area(Box{ .w = 2, .h = 3 })", "6 : int");
    EC_CHECK_EQ_I(eval(sess, "hidden()").st, EC_ERR_LOAD);
    /* :load makes all of a file's declarations visible, and its imports too. */
    EC_CHECK_EQ_I(ec_session_load(sess, "tools.ec"), EC_OK);
    EVAL_IS(sess, "helper(1) + loaded", "44 : int");
    EVAL_IS(sess, "area(Box{ .w = 4, .h = 4 })", "16 : int");
    EC_CHECK_EQ_I(ec_session_load(sess, "missing.ec"), EC_ERR_LOAD);
    EC_CHECK(has_diag(S, "cannot read 'missing.ec'"));
    ec_session_free(sess);
    ec_free(S);
}

/* A yielding evaluation can be cancelled, and the session goes on. */
EC_TEST(api_session_yield_cancel) {
    ec_Config cfg;
    ec_State *S;
    ec_Session *sess;
    ec_config_init(&cfg);
    cfg.instruction_limit = 10000;
    cfg.limit_mode = EC_LIMIT_YIELD;
    S = ec_new(&cfg);
    if (!S) return;
    sess = ec_session_new(S);
    if (!sess) {
        ec_free(S);
        return;
    }
    EVAL_IS(sess, "int n = 0;", "");
    EC_CHECK_EQ_I(eval(sess, "while (true) n++;").st, EC_YIELD);
    EC_CHECK_EQ_I(eval(sess, "n").st, EC_ERR_ARG); /* still suspended */
    ec_cancel(S);
    {
        EvalOut o = eval(sess, "n > 0");
        EC_CHECK_EQ_I(o.st, EC_OK);
        EC_CHECK_STR(o.text, "true : bool");
    }
    /* A declaration whose initializer is cancelled runs it again when used. */
    EC_CHECK_EQ_I(eval(sess, "int spin() { int i = 0; while (i < 1000000) i++; return i; }").st,
                  EC_OK);
    EC_CHECK_EQ_I(eval(sess, "int big = spin();").st, EC_YIELD);
    ec_cancel(S);
    {
        EvalOut o = eval(sess, "big");
        EC_CHECK_EQ_I(o.st, EC_YIELD);
        while (o.st == EC_YIELD) o.st = ec_resume(S);
        EC_CHECK_EQ_I(o.st, EC_OK);
        ec_pop(S, ec_get_top(S));
    }
    EVAL_IS(sess, "big", "1000000 : int");
    ec_session_free(sess);
    ec_free(S);
}

EC_TEST(api_value_stack) {
    ec_State *S = ec_new(NULL);
    size_t len = 0;
    const char *s;
    if (!S) return;
    EC_CHECK_EQ_I(ec_get_top(S), 0);
    EC_CHECK_EQ_I(ec_type_of(S, 0), EC_TYPE_NONE);
    EC_CHECK_EQ_I(ec_type_of(S, -1), EC_TYPE_NONE);
    ec_push_bool(S, 5);
    ec_push_int(S, -7);
    ec_push_double(S, 0.5);
    ec_push_string(S, "a\0b", 3);
    ec_push_cstring(S, "");
    EC_CHECK_EQ_I(ec_get_top(S), 5);
    EC_CHECK_EQ_I(ec_type_of(S, 0), EC_TYPE_BOOL);
    EC_CHECK_EQ_I(ec_to_bool(S, 0), 1);
    EC_CHECK_EQ_I((int)ec_to_int(S, 1), -7);
    EC_CHECK_EQ_I((int)ec_to_int(S, -4), -7);
    EC_CHECK(ec_to_double(S, 1) == -7.0); /* ints read as doubles */
    EC_CHECK(ec_to_double(S, 2) == 0.5);
    s = ec_to_string(S, 3, &len);
    EC_CHECK_EQ_U(len, 3);
    EC_CHECK(memcmp(s, "a\0b", 4) == 0); /* NUL-terminated after the bytes */
    s = ec_to_string(S, -1, &len);
    EC_CHECK(s != NULL && s[0] == '\0' && len == 0);
    /* wrong type or bad index: defaults */
    EC_CHECK_EQ_I((int)ec_to_int(S, 3), 0);
    EC_CHECK_STR(ec_to_string(S, 1, NULL), "");
    EC_CHECK_EQ_I(ec_to_bool(S, 99), 0);
    EC_CHECK_EQ_I(ec_type_of(S, -6), EC_TYPE_NONE);
    ec_pop(S, 2);
    EC_CHECK_EQ_I(ec_get_top(S), 3);
    ec_pop(S, 100);
    EC_CHECK_EQ_I(ec_get_top(S), 0);
    EC_CHECK_EQ_I(ec_push_string(S, NULL, 1), EC_ERR_ARG);
    EC_CHECK_EQ_I(ec_push_int(NULL, 1), EC_ERR_ARG);
    ec_free(S);
}

static ec_Status nat_make(ec_State *S, void *ud) {
    char buf[300];
    (void)ud;
    memset(buf, 'q', sizeof buf);
    snprintf(buf, 40, "%lld:", (long long)ec_to_int(S, 0));
    buf[strlen(buf)] = 'q';
    return ec_push_string(S, buf, sizeof buf);
}

/* Strings created by natives survive collections while the script uses them. */
EC_TEST(api_native_strings_and_gc) {
    const char *src = "int main() {\n"
                      "    string keep = make(0);\n"
                      "    int total = 0;\n"
                      "    for (int i = 1; i <= 20000; i++) total += make(i).len;\n"
                      "    return string_starts_with(keep, \"0:q\") ? total / 20000 : -1;\n"
                      "}\n";
    ec_Config cfg;
    ec_State *S;
    ec_Module *m = NULL;
    int code = 0;
    ec_config_init(&cfg);
    cfg.memory_limit = 2u << 20; /* the loop makes about 6 MiB of strings */
    S = ec_new(&cfg);
    if (!S) return;
    EC_CHECK_EQ_I(ec_register_native(S, "string make(int i)", nat_make, NULL), EC_OK);
    EC_CHECK_EQ_I(ec_load(S, "gcn.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 300);
    EC_CHECK(ec_gc_count(S) > 0);
    ec_free(S);
}

/* ec_disassemble lists one function or all of them; the session finds the
 * newest definition. */
typedef struct BigSink {
    char   buf[4096];
    size_t len;
} BigSink;

static void bigsink_write(void *ud, const char *data, size_t len) {
    BigSink *s = (BigSink *)ud;
    if (len > sizeof s->buf - 1 - s->len) len = sizeof s->buf - 1 - s->len;
    memcpy(s->buf + s->len, data, len);
    s->len += len;
    s->buf[s->len] = '\0';
}

EC_TEST(api_disassemble) {
    const char *src = "int twice(int x) { return x + x; }\n"
                      "export string hi() { return \"hi\\n\"; }\n"
                      "int main() { return twice(2); }\n";
    ec_State *S = ec_new(NULL);
    ec_Session *sess;
    ec_Module *m = NULL;
    BigSink out;
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "dis.ec", src, strlen(src), &m), EC_OK);

    memset(&out, 0, sizeof out);
    EC_CHECK_EQ_I(ec_disassemble(S, m, "main", bigsink_write, &out), EC_OK);
    EC_CHECK(strncmp(out.buf, "function main ", 14) == 0);
    EC_CHECK(strstr(out.buf, "CALL") && strstr(out.buf, "; twice"));
    EC_CHECK(!strstr(out.buf, "function twice"));

    memset(&out, 0, sizeof out);
    EC_CHECK_EQ_I(ec_disassemble(S, m, NULL, bigsink_write, &out), EC_OK);
    EC_CHECK(strstr(out.buf, "function twice ") != NULL);
    EC_CHECK(strstr(out.buf, "function hi [export]") != NULL);
    EC_CHECK(strstr(out.buf, "; \"hi\\n\"") != NULL);

    EC_CHECK_EQ_I(ec_disassemble(S, m, "nope", bigsink_write, &out), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "no function 'nope' in 'dis.ec'"));
    EC_CHECK_EQ_I(ec_disassemble(S, NULL, NULL, bigsink_write, &out), EC_ERR_ARG);
    ec_clear_diagnostics(S);

    sess = ec_session_new(S);
    if (!sess) {
        ec_free(S);
        return;
    }
    EVAL_IS(sess, "int f(int x) { return x; }", "");
    EVAL_IS(sess, "int f(int x) { return x * 3; }", "");
    memset(&out, 0, sizeof out);
    EC_CHECK_EQ_I(ec_session_disassemble(sess, "f", bigsink_write, &out), EC_OK);
    EC_CHECK(strstr(out.buf, "MUL") != NULL);
    EC_CHECK_EQ_I(ec_session_disassemble(sess, "g", bigsink_write, &out), EC_ERR_ARG);
    EC_CHECK(has_diag(S, "no function 'g' in the session"));
    ec_session_free(sess);
    ec_free(S);
}

/* With gc_stress every allocation collects first; programs still work. */
EC_TEST(api_gc_stress_config) {
    const char *src = "int main() {\n"
                      "    string s = \"\";\n"
                      "    for (int i = 0; i < 50; i++) s = format(\"%s%d\", s, i % 10);\n"
                      "    print(\"%d %s\", s.len, s[0:5]);\n"
                      "    return 0;\n"
                      "}\n";
    Sink out;
    ec_Config cfg;
    ec_State *S;
    ec_Module *m = NULL;
    int code = -1;
    ec_config_init(&cfg);
    memset(&out, 0, sizeof out);
    cfg.out = sink_write;
    cfg.err = sink_write;
    cfg.io_ud = &out;
    cfg.gc_stress = 1;
    S = ec_new(&cfg);
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "stress.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 0);
    EC_CHECK_STR(out.buf, "50 01234\n");
    ec_free(S);
}

/* Arena memory holding GC references keeps them alive, under collection at
 * every allocation, across resets; GC objects may hold arena pointers. */
EC_TEST(api_arena_gc_stress) {
    const char *src = "struct Node { string label; Node *next; int vals[..]; };\n"
                      "Node *head;\n"
                      "int main() {\n"
                      "    Arena *a = arena_create(128);\n"
                      "    int total = 0;\n"
                      "    for (int round = 0; round < 20; round++) {\n"
                      "        arena_reset(a);\n"
                      "        head = NULL;\n"
                      "        for (int i = 0; i < 30; i++) {\n"
                      "            Node *n = new(a) Node;\n"
                      "            n->label = format(\"n%d\", i);\n"
                      "            n->next = i % 2 == 0 ? new Node{ .label = \"gc\" } : head;\n"
                      "            array_push(n->vals, i);\n"
                      "            head = n;\n"
                      "            string junk = string_repeat(\"x\", 50);\n"
                      "        }\n"
                      "        total += head->vals[0] + head->label.len + head->next->label.len;\n"
                      "    }\n"
                      "    print(\"%d %s %s\", total, head->label, head->next->label);\n"
                      "    arena_destroy(a);\n"
                      "    return 0;\n"
                      "}\n";
    Sink out;
    ec_Config cfg;
    ec_State *S;
    ec_Module *m = NULL;
    int code = -1;
    ec_config_init(&cfg);
    memset(&out, 0, sizeof out);
    cfg.out = sink_write;
    cfg.err = sink_write;
    cfg.io_ud = &out;
    cfg.gc_stress = 1;
    S = ec_new(&cfg);
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "arena.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 0);
    /* Each round: node 29's value, label "n29" and its next, node 28. */
    EC_CHECK_STR(out.buf, "700 n29 n28\n");
    ec_free(S);
}

/* Arena memory counts against the memory limit, and destroy or reset
 * releases or reuses it: a loop that would allocate 64 MiB stays within 4. */
EC_TEST(api_arena_memory_limit) {
    const char *src = "int main() {\n"
                      "    for (int i = 0; i < 64; i++) {\n"
                      "        Arena *a = arena_create(65536);\n"
                      "        long xs[] = new(a) long[131072];\n" /* 1 MiB */
                      "        xs[131071] = i;\n"
                      "        arena_destroy(a);\n"
                      "    }\n"
                      "    Arena *r = arena_create(65536);\n"
                      "    for (int i = 0; i < 64; i++) {\n"
                      "        arena_reset(r);\n"
                      "        for (int j = 0; j < 16; j++) { long ys[] = new(r) long[8192]; ys[0] = j; }\n"
                      "    }\n"
                      "    return 0;\n"
                      "}\n";
    const char *over = "int main() {\n"
                       "    Arena *a = arena_create(0);\n"
                       "    try { long xs[] = new(a) long[1048576]; } catch (error e) { return 1; }\n"
                       "    return 2;\n"
                       "}\n";
    ec_Config cfg;
    ec_State *S;
    ec_Module *m = NULL;
    int code = -1;
    ec_config_init(&cfg);
    cfg.memory_limit = 4u << 20;
    cfg.err = NULL;
    S = ec_new(&cfg);
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "limit.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK(ec_memory_peak(S) <= cfg.memory_limit);
    /* 8 MiB in one arena allocation exceeds the limit; scripts cannot catch that. */
    EC_CHECK_EQ_I(ec_load(S, "over.ec", over, strlen(over), &m), EC_OK);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_ERR_MEMORY);
    ec_free(S);
}

static const ectest_case cases[] = {
    {"api_version", api_version},
    {"api_arena_gc_stress", api_arena_gc_stress},
    {"api_arena_memory_limit", api_arena_memory_limit},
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
    {"api_init_module", api_init_module},
    {"api_top_level_error", api_top_level_error},
    {"api_rejects_bad_arguments", api_rejects_bad_arguments},
    {"api_gc_reclaims_garbage", api_gc_reclaims_garbage},
    {"api_gc_live_data_exceeds_limit", api_gc_live_data_exceeds_limit},
    {"api_memory_error_is_uncatchable", api_memory_error_is_uncatchable},
    {"api_main_args", api_main_args},
    {"api_native_functions", api_native_functions},
    {"api_native_bad_prototypes", api_native_bad_prototypes},
    {"api_native_calls_are_type_checked", api_native_calls_are_type_checked},
    {"api_native_throw", api_native_throw},
    {"api_native_bad_results", api_native_bad_results},
    {"api_native_reenter", api_native_reenter},
    {"api_call_exported", api_call_exported},
    {"api_call_many_functions", api_call_many_functions},
    {"api_call_runtime_error", api_call_runtime_error},
    {"api_load_file", api_load_file},
    {"api_imports_virtual_files", api_imports_virtual_files},
    {"api_imports_shared_between_loads", api_imports_shared_between_loads},
    {"api_imports_failed_init_retries", api_imports_failed_init_retries},
    {"api_session_values", api_session_values},
    {"api_session_layers", api_session_layers},
    {"api_session_imports_and_load", api_session_imports_and_load},
    {"api_session_yield_cancel", api_session_yield_cancel},
    {"api_value_stack", api_value_stack},
    {"api_native_strings_and_gc", api_native_strings_and_gc},
    {"api_disassemble", api_disassemble},
    {"api_gc_stress_config", api_gc_stress_config},
};

int main(int argc, char **argv) {
    return ectest_run(cases, sizeof cases / sizeof cases[0], argc, argv);
}
