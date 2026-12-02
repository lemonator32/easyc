/*
 * lang_runner.c - runs one golden-test .ec file and checks its expectations.
 *
 * Directives are line comments anywhere in the file:
 *
 *   // expect: TEXT        one line of expected stdout (in order)
 *   // error: L:C TEXT     a load-time error at line L, column C whose message
 *                          contains TEXT (all load errors must be expected)
 *   // throws: TEXT        main ends with an uncaught error containing TEXT
 *   // exit: N             expected return value of main (default 0)
 *   // skip: REASON        skip this test (exit code 77, which CTest reports as skipped)
 *   // mode: MODE          run (default): ec_load + ec_run_main
 *                          check: ec_check only (load-time errors, nothing runs)
 *                          ast: ec_check, and stdout is the syntax tree without spans
 *                          incomplete: ec_check must return EC_INCOMPLETE
 *
 * Exit codes: 0 pass, 1 fail, 2 usage/IO error, 77 skipped.
 */
#include "easyc.h"
#include "host/host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXIT_SKIP 77
#define MAX_DIRECTIVES 512

typedef struct Buf {
    char  *data;
    size_t len, cap;
} Buf;

static void buf_append(Buf *b, const char *s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        size_t ncap = b->cap ? b->cap : 256;
        char *nd;
        while (ncap < b->len + n + 1) ncap *= 2;
        nd = (char *)realloc(b->data, ncap);
        if (!nd) {
            fputs("lang_runner: out of memory\n", stderr);
            exit(2);
        }
        b->data = nd;
        b->cap = ncap;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static const char *buf_str(const Buf *b) {
    return b->data ? b->data : "";
}

typedef struct Capture {
    Buf out, err;
} Capture;

static void sink_out(void *ud, const char *data, size_t len) {
    buf_append(&((Capture *)ud)->out, data, len);
}

static void sink_err(void *ud, const char *data, size_t len) {
    buf_append(&((Capture *)ud)->err, data, len);
}

typedef struct ExpectedError {
    unsigned    line, col;
    const char *text;
    int         matched;
} ExpectedError;

typedef struct Expectations {
    Buf           out;
    ExpectedError errors[MAX_DIRECTIVES];
    size_t        n_errors;
    const char   *throws;
    int           exit_code;
    const char   *skip;
    int           mode;
} Expectations;

enum { MODE_RUN, MODE_CHECK, MODE_AST, MODE_INCOMPLETE };

/* If `p` starts with `kw`, return the text after it (and one optional space). */
static const char *directive(const char *p, const char *kw) {
    size_t n = strlen(kw);
    if (strncmp(p, kw, n) != 0) return NULL;
    p += n;
    if (*p == ' ') p++;
    return p;
}

/* Parse directives out of `text`, which is modified in place (lines are
 * NUL-terminated) and must outlive `E`. */
static int parse_expectations(char *text, Expectations *E, const char *path) {
    char *line = text;
    unsigned lineno = 0;

    while (line) {
        char *nl = strchr(line, '\n');
        char *c;
        size_t ln;
        if (nl) *nl = '\0';
        ln = strlen(line);
        if (ln && line[ln - 1] == '\r') line[--ln] = '\0';
        lineno++;

        for (c = strstr(line, "//"); c; c = strstr(c + 2, "//")) {
            const char *p = c + 2, *v;
            while (*p == ' ') p++;
            if ((v = directive(p, "expect:")) != NULL) {
                buf_append(&E->out, v, strlen(v));
                buf_append(&E->out, "\n", 1);
            } else if ((v = directive(p, "error:")) != NULL) {
                ExpectedError *e;
                int consumed = 0;
                if (E->n_errors == MAX_DIRECTIVES) {
                    fprintf(stderr, "%s:%u: too many error directives\n", path, lineno);
                    return -1;
                }
                e = &E->errors[E->n_errors];
                if (sscanf(v, "%u:%u%n", &e->line, &e->col, &consumed) != 2) {
                    fprintf(stderr, "%s:%u: malformed error directive (want L:C TEXT)\n", path,
                            lineno);
                    return -1;
                }
                v += consumed;
                while (*v == ' ') v++;
                e->text = v;
                e->matched = 0;
                E->n_errors++;
            } else if ((v = directive(p, "throws:")) != NULL) {
                E->throws = v;
            } else if ((v = directive(p, "exit:")) != NULL) {
                E->exit_code = atoi(v);
            } else if ((v = directive(p, "skip:")) != NULL) {
                E->skip = v;
            } else if ((v = directive(p, "mode:")) != NULL) {
                if (strcmp(v, "run") == 0) E->mode = MODE_RUN;
                else if (strcmp(v, "check") == 0) E->mode = MODE_CHECK;
                else if (strcmp(v, "ast") == 0) E->mode = MODE_AST;
                else if (strcmp(v, "incomplete") == 0) E->mode = MODE_INCOMPLETE;
                else {
                    fprintf(stderr, "%s:%u: unknown mode '%s'\n", path, lineno, v);
                    return -1;
                }
            } else {
                continue;
            }
            break; /* one directive per line */
        }
        line = nl ? nl + 1 : NULL;
    }
    return 0;
}

static void dump_diagnostics(ec_State *S, const char *src, size_t len) {
    size_t n = 0, i;
    const ec_Diagnostic *d = ec_diagnostics(S, &n);
    for (i = 0; i < n; i++) {
        char buf[2048];
        ec_diagnostic_format(&d[i], src, len, 0, buf, sizeof buf);
        fprintf(stderr, "  %s", buf);
    }
}

static int check_load_errors(ec_State *S, Expectations *E) {
    size_t n = 0, i, j;
    const ec_Diagnostic *d = ec_diagnostics(S, &n);
    int ok = 1;

    for (i = 0; i < n; i++) {
        int found = 0;
        if (d[i].severity != EC_SEV_ERROR) continue;
        for (j = 0; j < E->n_errors; j++) {
            ExpectedError *e = &E->errors[j];
            if (e->line == d[i].line && e->col == d[i].col && strstr(d[i].message, e->text)) {
                e->matched = 1;
                found = 1;
            }
        }
        if (!found) {
            fprintf(stderr, "FAIL unexpected error %u:%u: %s\n", (unsigned)d[i].line,
                    (unsigned)d[i].col, d[i].message);
            ok = 0;
        }
    }
    for (j = 0; j < E->n_errors; j++) {
        if (!E->errors[j].matched) {
            fprintf(stderr, "FAIL missing expected error %u:%u: %s\n", E->errors[j].line,
                    E->errors[j].col, E->errors[j].text);
            ok = 0;
        }
    }
    return ok;
}

int main(int argc, char **argv) {
    const char *path;
    char *src = NULL, *scratch = NULL;
    size_t len = 0;
    Expectations *E;
    Capture cap;
    ec_Config cfg;
    ec_State *S;
    ec_Module *m = NULL;
    ec_Status st;
    int ok = 1, rc;

    if (argc != 2) {
        fputs("usage: ec_lang_runner <file.ec>\n", stderr);
        return 2;
    }
    path = argv[1];
    if (ec_host_read_file(path, &src, &len) != 0) {
        perror(path);
        return 2;
    }

    /* From here on, every exit goes through `done` so nothing leaks
     * (the sanitizer builds treat leaks as failures). */
    memset(&cap, 0, sizeof cap);
    S = NULL;
    E = (Expectations *)calloc(1, sizeof *E);
    scratch = (char *)malloc(len + 1);
    if (!E || !scratch) {
        fputs("lang_runner: out of memory\n", stderr);
        rc = 2;
        goto done;
    }
    memcpy(scratch, src, len + 1);
    if (parse_expectations(scratch, E, path) != 0) {
        rc = 2;
        goto done;
    }

    if (E->skip) {
        printf("SKIP %s: %s\n", path, E->skip);
        rc = EXIT_SKIP;
        goto done;
    }

    ec_config_init(&cfg);
    cfg.out = sink_out;
    cfg.err = sink_err;
    cfg.io_ud = &cap;
    S = ec_new(&cfg);
    if (!S) {
        fputs("lang_runner: ec_new failed\n", stderr);
        rc = 2;
        goto done;
    }

    if (E->mode != MODE_RUN) {
        unsigned flags = E->mode == MODE_AST ? EC_CHECK_DUMP_AST | EC_CHECK_NO_SPANS : 0u;
        ec_Status want = E->mode == MODE_INCOMPLETE ? EC_INCOMPLETE
                         : E->n_errors            ? EC_ERR_LOAD
                                                  : EC_OK;
        st = ec_check(S, path, src, len, flags);
        /* An error at end of input is "incomplete"; error tests accept both. */
        if (st != want && !(want == EC_ERR_LOAD && st == EC_INCOMPLETE)) {
            fprintf(stderr, "FAIL ec_check returned %s, expected %s\n", ec_status_name(st),
                    ec_status_name(want));
            dump_diagnostics(S, src, len);
            ok = 0;
        } else if (E->n_errors && !check_load_errors(S, E)) {
            dump_diagnostics(S, src, len);
            ok = 0;
        }
        if (strcmp(buf_str(&cap.out), buf_str(&E->out)) != 0) {
            fprintf(stderr, "FAIL stdout mismatch\n--- expected ---\n%s--- actual ---\n%s",
                    buf_str(&E->out), buf_str(&cap.out));
            ok = 0;
        }
        goto report;
    }

    st = ec_load(S, path, src, len, &m);
    if (E->n_errors > 0) {
        if (st != EC_ERR_LOAD) {
            fprintf(stderr, "FAIL expected load errors, ec_load returned %s\n",
                    ec_status_name(st));
            ok = 0;
        }
        if (!check_load_errors(S, E)) {
            ok = 0;
            dump_diagnostics(S, src, len);
        }
    } else if (st != EC_OK) {
        fprintf(stderr, "FAIL ec_load returned %s\n", ec_status_name(st));
        dump_diagnostics(S, src, len);
        ok = 0;
    } else {
        int code = 0;
        st = ec_run_main(S, m, &code);
        if (E->throws) {
            if (st != EC_ERR_RUNTIME) {
                fprintf(stderr, "FAIL expected an uncaught error, got %s\n", ec_status_name(st));
                ok = 0;
            } else if (!strstr(buf_str(&cap.err), E->throws)) {
                fprintf(stderr, "FAIL error output does not contain '%s':\n%s\n", E->throws,
                        buf_str(&cap.err));
                ok = 0;
            }
        } else if (st != EC_OK) {
            fprintf(stderr, "FAIL ec_run_main returned %s\n%s", ec_status_name(st),
                    buf_str(&cap.err));
            ok = 0;
        } else if (code != E->exit_code) {
            fprintf(stderr, "FAIL main returned %d, expected %d\n", code, E->exit_code);
            ok = 0;
        }
        if (strcmp(buf_str(&cap.out), buf_str(&E->out)) != 0) {
            fprintf(stderr, "FAIL stdout mismatch\n--- expected ---\n%s--- actual ---\n%s",
                    buf_str(&E->out), buf_str(&cap.out));
            ok = 0;
        }
    }

report:
    if (ok) printf("PASS %s\n", path);
    rc = ok ? 0 : 1;

done:
    ec_free(S);
    free(cap.out.data);
    free(cap.err.data);
    if (E) free(E->out.data);
    free(E);
    free(scratch);
    free(src);
    return rc;
}
