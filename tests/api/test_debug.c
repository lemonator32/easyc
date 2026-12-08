/*
 * test_debug.c - the debugging API (easyc.h, "Debugging"): events, stepping
 * information, inspecting frames and variables, pausing and stopping.
 */
#include "easyc.h"
#include "ectest.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* A hook that records every event as a line of text, optionally showing
 * the innermost frame's variables, and answers with a scripted action. */
typedef struct Rec {
    char           log[8192];
    size_t         len;
    int            show_vars;
    uint32_t       act_line;   /* answer `act` at the first line event on this line */
    ec_DebugAction act;
    int            acted;
    int            on_error_act; /* answer `act` to error events instead */
    ec_State      *S;
    ec_Module     *m;
    ec_Status      call_in_hook; /* what ec_call returned inside the hook */
    int            remove_at_line; /* remove the hook at this line */
} Rec;

static void rec_printf(Rec *r, const char *fmt, ...) {
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(r->log + r->len, sizeof r->log - r->len, fmt, ap);
    va_end(ap);
    if (n > 0) r->len += (size_t)n;
    if (r->len >= sizeof r->log) r->len = sizeof r->log - 1;
}

static ec_DebugAction rec_hook(ec_State *S, const ec_DebugInfo *info, void *ud) {
    Rec *r = (Rec *)ud;
    const char *ev = info->event == EC_DEBUG_LINE     ? "line"
                     : info->event == EC_DEBUG_RETURN ? "ret"
                                                      : "error";
    rec_printf(r, "%s %s:%u %zu", ev, info->function, (unsigned)info->line, info->depth);
    if (info->event == EC_DEBUG_ERROR)
        rec_printf(r, " [%s] code=%d caught=%d", info->message, info->code, info->caught);
    if (r->show_vars) {
        ec_FrameInfo fi;
        uint32_t i;
        if (ec_debug_frame(S, 0, &fi) == EC_OK) {
            for (i = 0; i < fi.nlocals; i++) {
                ec_LocalInfo v;
                if (ec_debug_local(S, 0, i, &v) == EC_OK) rec_printf(r, " %s=%s", v.name, v.value);
            }
        }
    }
    rec_printf(r, "\n");
    if (r->remove_at_line && info->line == (uint32_t)r->remove_at_line)
        ec_set_debug_hook(S, NULL, NULL);
    if (r->m && info->event == EC_DEBUG_LINE && !r->call_in_hook)
        r->call_in_hook = ec_call(S, r->m, "f", 0);
    if (!r->acted && ((r->on_error_act && info->event == EC_DEBUG_ERROR) ||
                      (!r->on_error_act && r->act_line && info->event == EC_DEBUG_LINE &&
                       info->line == r->act_line))) {
        r->acted = 1;
        return r->act;
    }
    return EC_DEBUG_CONTINUE;
}

static ec_State *debug_state(int debug_info) {
    ec_Config cfg;
    ec_config_init(&cfg);
    cfg.debug_info = debug_info;
    return ec_new(&cfg);
}

static const char *const PROG = "int g = 7;\n"                       /* 1 */
                                "int sq(int x) {\n"                  /* 2 */
                                "    int r = x * x;\n"               /* 3 */
                                "    return r;\n"                    /* 4 */
                                "}\n"                                /* 5 */
                                "int main() {\n"                     /* 6 */
                                "    int total = 0;\n"               /* 7 */
                                "    for (int i = 0; i < 2; i++) {\n" /* 8 */
                                "        total += sq(i);\n"          /* 9 */
                                "    }\n"                            /* 10 */
                                "    return total + g;\n"            /* 11 */
                                "}\n";

/* Line events start lines, enter functions and repeat for loops; return
 * events mark a caller continuing mid-line; variables appear once declared. */
EC_TEST(debug_line_and_return_events) {
    ec_State *S = debug_state(1);
    ec_Module *m = NULL;
    Rec r;
    int code = 0;
    if (!S) return;
    memset(&r, 0, sizeof r);
    r.show_vars = 1;
    EC_CHECK_EQ_I(ec_load(S, "p.ec", PROG, strlen(PROG), &m), EC_OK);
    ec_set_debug_hook(S, rec_hook, &r);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 8);
    EC_CHECK_STR(r.log, "line <top level>:1 2\n"
                        "line main:7 1\n"
                        "line main:8 1 total=0\n"
                        "line main:9 1 total=0 i=0\n"
                        "line sq:3 2 x=0\n"
                        "line sq:4 2 x=0 r=0\n"
                        "ret main:9 1 total=0 i=0\n"
                        "line main:8 1 total=0 i=0\n"
                        "line main:9 1 total=0 i=1\n"
                        "line sq:3 2 x=1\n"
                        "line sq:4 2 x=1 r=1\n"
                        "ret main:9 1 total=0 i=1\n"
                        "line main:8 1 total=1 i=1\n"
                        "line main:11 1 total=1\n");

    /* Without a hook the program runs as usual (and is not reported). */
    ec_set_debug_hook(S, NULL, NULL);
    r.len = 0;
    r.log[0] = '\0';
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 8);
    EC_CHECK_STR(r.log, "");
    ec_free(S);
}

typedef struct Inspect {
    int      checked;
    uint32_t line;
    char     out[2048];
} Inspect;

static ec_DebugAction inspect_hook(ec_State *S, const ec_DebugInfo *info, void *ud) {
    Inspect *in = (Inspect *)ud;
    ec_FrameInfo fi;
    size_t len = 0, f, depth;
    uint32_t i;
    if (info->event != EC_DEBUG_LINE || info->line != in->line || in->checked) return EC_DEBUG_CONTINUE;
    in->checked = 1;
    depth = ec_debug_depth(S);
    for (f = 0; f < depth; f++) {
        if (ec_debug_frame(S, f, &fi) != EC_OK) continue;
        len += (size_t)snprintf(in->out + len, sizeof in->out - len, "#%zu %s %s:%u:", f,
                                fi.function, fi.file, (unsigned)fi.line);
        for (i = 0; i < fi.nlocals; i++) {
            ec_LocalInfo v;
            if (ec_debug_local(S, f, i, &v) != EC_OK) continue;
            len += (size_t)snprintf(in->out + len, sizeof in->out - len, " %s:%s=%.*s", v.name,
                                    v.type, (int)v.value_len, v.value);
        }
        for (i = 0; i < fi.nglobals; i++) {
            ec_LocalInfo v;
            if (ec_debug_global(S, f, i, &v) != EC_OK) continue;
            len += (size_t)snprintf(in->out + len, sizeof in->out - len, " global %s=%s", v.name,
                                    v.value);
        }
        len += (size_t)snprintf(in->out + len, sizeof in->out - len, "\n");
    }
    if (ec_debug_frame(S, depth, &fi) == EC_OK) in->checked = 2; /* no such frame */
    {
        ec_LocalInfo v;
        if (ec_debug_local(S, 0, 999, &v) == EC_OK) in->checked = 3;
    }
    return EC_DEBUG_CONTINUE;
}

/* Frames and variables: callers, shadowing, boxed variables (their address
 * is taken), structs, strings, arrays, globals of the frame's file. */
EC_TEST(debug_inspect_frames_and_variables) {
    const char *src = "struct P { int x; string s; };\n"           /* 1 */
                      "string label = \"lbl\";\n"                    /* 2 */
                      "int inner(P p, int n) {\n"                    /* 3 */
                      "    int k = n;\n"                             /* 4 */
                      "    {\n"                                      /* 5 */
                      "        int k = n * 2;\n"                     /* 6 */
                      "        int *pk = &k;\n"                      /* 7 */
                      "        return *pk + p.x;\n"                  /* 8 */
                      "    }\n"                                      /* 9 */
                      "}\n"                                          /* 10 */
                      "int main() {\n"                               /* 11 */
                      "    int xs[3] = {1, 2, 3};\n"                 /* 12 */
                      "    P p = P{ .x = 5, .s = \"hi\" };\n"        /* 13 */
                      "    return inner(p, xs[1]);\n"                /* 14 */
                      "}\n";
    ec_State *S = debug_state(1);
    ec_Module *m = NULL;
    Inspect in;
    int code = 0;
    if (!S) return;
    memset(&in, 0, sizeof in);
    in.line = 8;
    EC_CHECK_EQ_I(ec_load(S, "/work/v.ec", src, strlen(src), &m), EC_OK);
    ec_set_debug_hook(S, inspect_hook, &in);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 9);
    EC_CHECK_EQ_I(in.checked, 1);
    EC_CHECK_STR(in.out,
                 "#0 inner /work/v.ec:8: p:P=P{ .x = 5, .s = \"hi\" } n:int=2 k:int=2 k:int=4 "
                 "pk:int *=&4 global label=\"lbl\"\n"
                 "#1 main /work/v.ec:14: xs:int[3]={1, 2, 3} p:P=P{ .x = 5, .s = \"hi\" } "
                 "global label=\"lbl\"\n");
    /* Outside a run there is nothing to inspect. */
    EC_CHECK_EQ_U(ec_debug_depth(S), 0);
    {
        ec_FrameInfo fi;
        EC_CHECK_EQ_I(ec_debug_frame(S, 0, &fi), EC_ERR_ARG);
    }
    ec_free(S);

    /* Without debug_info, frames are known but variables are not. */
    S = debug_state(0);
    if (!S) return;
    memset(&in, 0, sizeof in);
    in.line = 8;
    EC_CHECK_EQ_I(ec_load(S, "/work/v.ec", src, strlen(src), &m), EC_OK);
    ec_set_debug_hook(S, inspect_hook, &in);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_STR(in.out, "#0 inner /work/v.ec:8:\n#1 main /work/v.ec:14:\n");
    ec_free(S);
}

/* Error events come before unwinding, and say whether a catch block will
 * handle the error (a defer's cleanup does not count). */
EC_TEST(debug_error_events) {
    const char *src = "int risky(int d) {\n"                                   /* 1 */
                      "    defer print(\"cleanup\");\n"                         /* 2 */
                      "    return 10 / d;\n"                                    /* 3 */
                      "}\n"                                                     /* 4 */
                      "int main() {\n"                                          /* 5 */
                      "    try { risky(0); } catch (error e) { }\n"             /* 6 */
                      "    try { throw error{\"mine\", 7}; } catch (error e) { }\n" /* 7 */
                      "    return risky(0);\n"                                  /* 8 */
                      "}\n";
    ec_State *S = debug_state(1);
    ec_Module *m = NULL;
    Rec r;
    int code = 0;
    const char *p;
    if (!S) return;
    memset(&r, 0, sizeof r);
    EC_CHECK_EQ_I(ec_load(S, "e.ec", src, strlen(src), &m), EC_OK);
    ec_set_debug_hook(S, rec_hook, &r);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_ERR_RUNTIME);
    p = strstr(r.log, "error risky:3 2 [division by zero] code=-1 caught=1\n");
    EC_CHECK(p != NULL);
    if (p) p = strstr(p + 1, "error main:7 1 [mine] code=7 caught=1\n");
    EC_CHECK(p != NULL);
    if (p) p = strstr(p + 1, "error risky:3 2 [division by zero] code=-1 caught=0\n");
    EC_CHECK(p != NULL);
    /* The defer rethrows: that is reported too, still uncaught. */
    if (p) p = strstr(p + 1, "error risky:2 2 [division by zero] code=-1 caught=0\n");
    EC_CHECK(p != NULL);

    /* EC_DEBUG_STOP at an error ends the run at once, uncatchably. */
    memset(&r, 0, sizeof r);
    r.on_error_act = 1;
    r.act = EC_DEBUG_STOP;
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_ERR_LIMIT);
    EC_CHECK(ec_last_error(S) != NULL &&
             strcmp(ec_last_error(S)->message, "stopped by the debugger") == 0);
    EC_CHECK(strstr(r.log, "error main:7") == NULL);
    ec_free(S);
}

/* EC_DEBUG_PAUSE suspends the run; it can be inspected, then resumed
 * without the event repeating. EC_DEBUG_STOP ends it. */
EC_TEST(debug_pause_and_stop) {
    ec_State *S = debug_state(1);
    ec_Module *m = NULL;
    Rec r;
    int code = 0;
    ec_FrameInfo fi;
    ec_LocalInfo v;
    if (!S) return;
    memset(&r, 0, sizeof r);
    r.act_line = 4;
    r.act = EC_DEBUG_PAUSE;
    EC_CHECK_EQ_I(ec_load(S, "p.ec", PROG, strlen(PROG), &m), EC_OK);
    ec_set_debug_hook(S, rec_hook, &r);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_YIELD);
    EC_CHECK_EQ_U(ec_debug_depth(S), 2);
    EC_CHECK_EQ_I(ec_debug_frame(S, 0, &fi), EC_OK);
    EC_CHECK_STR(fi.function, "sq");
    EC_CHECK_EQ_U(fi.line, 4);
    EC_CHECK_EQ_I(ec_debug_local(S, 0, 1, &v), EC_OK);
    EC_CHECK_STR(v.name, "r");
    EC_CHECK_STR(v.value, "0");
    EC_CHECK_EQ_I(ec_debug_frame(S, 1, &fi), EC_OK);
    EC_CHECK_STR(fi.function, "main");
    EC_CHECK_EQ_U(fi.line, 9);
    EC_CHECK_EQ_I(ec_resume(S), EC_OK);
    EC_CHECK_EQ_I(code, 8);
    /* sq:4 was reported once, then the run went on. */
    {
        const char *first = strstr(r.log, "line sq:4 2\n");
        EC_CHECK(first != NULL && strstr(first, "ret main:9 1\n") == first + strlen("line sq:4 2\n"));
    }

    memset(&r, 0, sizeof r);
    r.act_line = 9;
    r.act = EC_DEBUG_STOP;
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_ERR_LIMIT);
    EC_CHECK(strstr(r.log, "sq:3") == NULL);
    EC_CHECK_EQ_U(ec_debug_depth(S), 0);
    /* The state is usable afterwards. */
    ec_set_debug_hook(S, NULL, NULL);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 8);
    ec_free(S);
}

static ec_Status nat_call_f(ec_State *S, void *ud) {
    ec_Status st = ec_call(S, *(ec_Module **)ud, "f", 0);
    if (st != EC_OK) return st;
    return ec_push_int(S, ec_to_int(S, -1) + 1);
}

/* A run started by a native function reports its events with the outer
 * frames below; pausing there is not possible (acts as continue). Scripts
 * cannot run inside the hook; the hook may remove itself. */
EC_TEST(debug_nested_runs_and_restrictions) {
    const char *src = "export int f() {\n"        /* 1 */
                      "    return 40;\n"          /* 2 */
                      "}\n"                       /* 3 */
                      "int main() {\n"            /* 4 */
                      "    int a = call_f();\n"   /* 5 */
                      "    int b = a + 1;\n"      /* 6 */
                      "    return b;\n"           /* 7 */
                      "}\n";
    ec_State *S = debug_state(1);
    ec_Module *m = NULL;
    Rec r;
    int code = 0;
    if (!S) return;
    EC_CHECK_EQ_I(ec_register_native(S, "int call_f()", nat_call_f, &m), EC_OK);
    EC_CHECK_EQ_I(ec_load(S, "n.ec", src, strlen(src), &m), EC_OK);
    memset(&r, 0, sizeof r);
    r.act_line = 2;
    r.act = EC_DEBUG_PAUSE;
    ec_set_debug_hook(S, rec_hook, &r);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 42);
    EC_CHECK_STR(r.log, "line main:5 1\n"
                        "line f:2 2\n"
                        "ret main:5 1\n"
                        "line main:6 1\n"
                        "line main:7 1\n");

    /* ec_call inside the hook is refused; removing the hook works. */
    memset(&r, 0, sizeof r);
    r.S = S;
    r.m = m;
    r.remove_at_line = 6;
    ec_set_debug_hook(S, rec_hook, &r);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 42);
    EC_CHECK_EQ_I(r.call_in_hook, EC_ERR_ARG);
    EC_CHECK_STR(r.log, "line main:5 1\nline f:2 2\nret main:5 1\nline main:6 1\n");
    ec_clear_diagnostics(S);
    ec_free(S);
}

static int read_virtual(void *ud, const char *path, char **data, size_t *len) {
    (void)ud;
    if (strcmp(path, "/proj/lib/util.ec") == 0) {
        static const char util[] = "\n\nexport int twice(int v) {\n\n    return v * 2;\n}\n";
        *data = (char *)util;
        *len = sizeof util - 1;
        return 0;
    }
    return -1;
}

/* Where breakpoints can go: lines with code, files matched by their last
 * path components, functions by name; and the source text. */
EC_TEST(debug_code_lines_and_source) {
    const char *src = "import \"lib/util.ec\";\n"  /* 1 */
                      "\n"                          /* 2 */
                      "int main() {\n"              /* 3 */
                      "    // comment\n"            /* 4 */
                      "    return twice(21);\n"     /* 5 */
                      "}\n";
    ec_Config cfg;
    ec_State *S;
    ec_Module *m = NULL;
    const char *file = NULL;
    size_t len = 0;
    const char *text;
    ec_config_init(&cfg);
    cfg.read_file = read_virtual;
    S = ec_new(&cfg);
    if (!S) return;
    EC_CHECK_EQ_I(ec_load(S, "/proj/main.ec", src, strlen(src), &m), EC_OK);
    EC_CHECK_EQ_U(ec_debug_code_line(S, "main.ec", 4, &file), 5);
    EC_CHECK_STR(file, "/proj/main.ec");
    EC_CHECK_EQ_U(ec_debug_code_line(S, "/proj/main.ec", 1, NULL), 5); /* headers have no code */
    EC_CHECK_EQ_U(ec_debug_code_line(S, "main.ec", 7, NULL), 0);
    EC_CHECK_EQ_U(ec_debug_code_line(S, "lib/util.ec", 1, &file), 5);
    EC_CHECK_STR(file, "/proj/lib/util.ec");
    EC_CHECK_EQ_U(ec_debug_code_line(S, "util.ec", 4, NULL), 5);
    EC_CHECK_EQ_U(ec_debug_code_line(S, "til.ec", 1, &file), 0); /* not a path component */
    EC_CHECK(file == NULL);
    EC_CHECK_EQ_U(ec_debug_function_line(S, "twice", &file), 5);
    EC_CHECK_STR(file, "/proj/lib/util.ec");
    EC_CHECK_EQ_U(ec_debug_function_line(S, "nope", &file), 0);
    text = ec_debug_source(S, "/proj/main.ec", &len);
    EC_CHECK(text != NULL && len == strlen(src) && memcmp(text, src, len) == 0);
    EC_CHECK(ec_debug_source(S, "main.ec", &len) == NULL);
    ec_free(S);
}

/* A switch clause entered directly does not show the variables of the
 * clauses before it (their slots were never written on that path). */
EC_TEST(debug_switch_clause_scopes) {
    const char *src = "int main() {\n"                        /* 1 */
                      "    int total = 0;\n"                  /* 2 */
                      "    for (int k = 0; k < 2; k++) {\n"   /* 3 */
                      "        switch (k) {\n"                /* 4 */
                      "        case 0:\n"                     /* 5 */
                      "            string s = \"zero\";\n"   /* 6 */
                      "            total += 4;\n"             /* 7 */
                      "            break;\n"                  /* 8 */
                      "        default:\n"                    /* 9 */
                      "            total += 1;\n"             /* 10 */
                      "            break;\n"                  /* 11 */
                      "        }\n"                           /* 12 */
                      "    }\n"                               /* 13 */
                      "    return total;\n"                   /* 14 */
                      "}\n";
    ec_State *S = debug_state(1);
    ec_Module *m = NULL;
    Rec r;
    int code = 0;
    if (!S) return;
    memset(&r, 0, sizeof r);
    r.show_vars = 1;
    EC_CHECK_EQ_I(ec_load(S, "sw.ec", src, strlen(src), &m), EC_OK);
    ec_set_debug_hook(S, rec_hook, &r);
    EC_CHECK_EQ_I(ec_run_main(S, m, &code), EC_OK);
    EC_CHECK_EQ_I(code, 5);
    EC_CHECK(strstr(r.log, "line main:7 1 total=0 k=0 s=\"zero\"\n") != NULL);
    EC_CHECK(strstr(r.log, "line main:10 1 total=4 k=1\n") != NULL);
    ec_free(S);
}

static const ectest_case cases[] = {
    {"debug_switch_clause_scopes", debug_switch_clause_scopes},
    {"debug_line_and_return_events", debug_line_and_return_events},
    {"debug_inspect_frames_and_variables", debug_inspect_frames_and_variables},
    {"debug_error_events", debug_error_events},
    {"debug_pause_and_stop", debug_pause_and_stop},
    {"debug_nested_runs_and_restrictions", debug_nested_runs_and_restrictions},
    {"debug_code_lines_and_source", debug_code_lines_and_source},
};

int main(int argc, char **argv) {
    return ectest_run(cases, sizeof cases / sizeof cases[0], argc, argv);
}
