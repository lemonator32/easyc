#include "ectest.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void ectest_fail(ectest_ctx *t, const char *file, int line, const char *fmt, ...) {
    va_list ap;
    t->failures++;
    fprintf(stderr, "  %s:%d: [%s] ", file, line, t->name);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

/* Print a string with control characters escaped, so diffs are readable. */
static void print_escaped(const char *s) {
    fputc('"', stderr);
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '\n') fputs("\\n", stderr);
        else if (c == '\t') fputs("\\t", stderr);
        else if (c == '\x1b') fputs("\\e", stderr);
        else if (c == '"' || c == '\\') fprintf(stderr, "\\%c", c);
        else if (c < 0x20) fprintf(stderr, "\\x%02x", c);
        else fputc(c, stderr);
    }
    fputs("\"\n", stderr);
}

int ectest_str_eq(ectest_ctx *t, const char *file, int line, const char *a_expr,
                  const char *actual, const char *expected) {
    if (actual && expected && strcmp(actual, expected) == 0) return 1;
    if (!actual && !expected) return 1;
    ectest_fail(t, file, line, "string mismatch for %s", a_expr);
    fputs("    expected: ", stderr);
    print_escaped(expected);
    fputs("    actual:   ", stderr);
    print_escaped(actual);
    return 0;
}

int ectest_run(const ectest_case *cases, size_t count, int argc, char **argv) {
    const char *filter = argc > 1 ? argv[1] : NULL;
    size_t i, ran = 0, failed = 0;

    for (i = 0; i < count; i++) {
        ectest_ctx t;
        if (filter && !strstr(cases[i].name, filter)) continue;
        t.name = cases[i].name;
        t.failures = 0;
        cases[i].func(&t);
        ran++;
        if (t.failures) {
            failed++;
            fprintf(stderr, "FAIL %s\n", cases[i].name);
        } else {
            printf("ok   %s\n", cases[i].name);
        }
    }
    printf("%zu run, %zu failed\n", ran, failed);
    if (ran == 0) {
        fprintf(stderr, "no tests matched\n");
        return 1;
    }
    return failed ? 1 : 0;
}
