/*
 * wren_run.c - run one Wren script, for the benchmark comparison.
 *
 * Wren's core library has no stand-alone interpreter (its command-line tool
 * is a separate project built on libuv), so this is the smallest host that
 * runs a file: System.print goes to standard output and errors to standard
 * error. Exit status: 0, 65 for a compile error, 70 for a runtime error.
 */
#include <stdio.h>
#include <stdlib.h>

#include "wren.h"

static void write_fn(WrenVM *vm, const char *text) {
    (void)vm;
    fputs(text, stdout);
}

static void error_fn(WrenVM *vm, WrenErrorType type, const char *module, int line,
                     const char *msg) {
    (void)vm;
    switch (type) {
    case WREN_ERROR_COMPILE: fprintf(stderr, "%s:%d: %s\n", module, line, msg); break;
    case WREN_ERROR_RUNTIME: fprintf(stderr, "error: %s\n", msg); break;
    case WREN_ERROR_STACK_TRACE: fprintf(stderr, "  at %s (%s:%d)\n", msg, module, line); break;
    }
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    char *buf;
    long n;
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    buf = malloc((size_t)n + 1);
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        buf = NULL;
    }
    if (buf) buf[n] = '\0';
    fclose(f);
    return buf;
}

int main(int argc, char **argv) {
    WrenConfiguration cfg;
    WrenVM *vm;
    WrenInterpretResult r;
    char *source;
    if (argc != 2) {
        fprintf(stderr, "usage: wren_run file.wren\n");
        return 64;
    }
    source = read_file(argv[1]);
    if (!source) {
        perror(argv[1]);
        return 66;
    }
    wrenInitConfiguration(&cfg);
    cfg.writeFn = write_fn;
    cfg.errorFn = error_fn;
    vm = wrenNewVM(&cfg);
    r = wrenInterpret(vm, "main", source);
    wrenFreeVM(vm);
    free(source);
    return r == WREN_RESULT_SUCCESS ? 0 : r == WREN_RESULT_COMPILE_ERROR ? 65 : 70;
}
