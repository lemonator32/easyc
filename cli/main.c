/*
 * main.c - the `easyc` command-line tool.
 *
 * Uses only the public API (include/easyc.h) plus the optional host helpers.
 */
#include "easyc.h"
#include "host/host.h"
#include "term.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Exit codes (BSD sysexits). */
enum {
    EXIT_USAGE = 64,
    EXIT_DATAERR = 65,  /* program failed to load (parse / type errors) */
    EXIT_NOINPUT = 66,  /* source file could not be read */
    EXIT_SOFTWARE = 70  /* uncaught EasyC error or internal failure */
};

#define MAX_SEARCH_PATHS 64

typedef struct Options {
    const char *file;
    const char *search[MAX_SEARCH_PATHS]; /* -I */
    size_t      nsearch;
    size_t      mem_limit;
    uint64_t    max_instructions;
    int         color; /* -1 = auto */
} Options;

static void usage(FILE *f) {
    fputs("usage: easyc <file.ec> [args...]          run a program\n"
          "       easyc run [options] <file.ec> [args...]\n"
          "       easyc check [options] <file.ec>   parse and type-check only\n"
          "       easyc repl                        interactive session\n"
          "       easyc --version | --help\n"
          "\n"
          "options:\n"
          "  -I DIR                  also look for imported files in DIR (repeatable)\n"
          "  --mem-limit=SIZE        cap interpreter memory (e.g. 64M; suffixes K, M, G)\n"
          "  --max-instructions=N    cap executed instructions\n"
          "  --color, --no-color     force or disable colored diagnostics\n",
          f);
}

static int parse_u64(const char *s, uint64_t *out, uint64_t *mul_out) {
    uint64_t v = 0, mul = 1;
    if (*s < '0' || *s > '9') return -1;
    while (*s >= '0' && *s <= '9') {
        unsigned d = (unsigned)(*s - '0');
        if (v > (UINT64_MAX - d) / 10) return -1;
        v = v * 10 + d;
        s++;
    }
    if (mul_out) {
        switch (*s) {
        case 'k': case 'K': mul = 1024u; s++; break;
        case 'm': case 'M': mul = 1024u * 1024u; s++; break;
        case 'g': case 'G': mul = 1024u * 1024u * 1024u; s++; break;
        default: break;
        }
        *mul_out = mul;
    }
    if (*s) return -1;
    *out = v;
    return 0;
}

static int parse_size(const char *s, size_t *out) {
    uint64_t v, mul;
    if (parse_u64(s, &v, &mul) != 0) return -1;
    if (v > (uint64_t)SIZE_MAX / mul) return -1;
    *out = (size_t)(v * mul);
    return 0;
}

/* Parse options up to the file name. Returns the index of the first argument
 * after the file, or -1 after printing an error. */
static int parse_options(int argc, char **argv, Options *o) {
    int i;
    o->file = NULL;
    o->mem_limit = 0;
    o->max_instructions = 0;
    o->color = -1;
    o->nsearch = 0;

    for (i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (strncmp(a, "-I", 2) == 0) {
            const char *dir = a[2] ? a + 2 : (i + 1 < argc ? argv[++i] : NULL);
            if (!dir || !dir[0]) {
                fputs("easyc: -I needs a directory\n", stderr);
                return -1;
            }
            if (o->nsearch == MAX_SEARCH_PATHS) {
                fputs("easyc: too many -I directories\n", stderr);
                return -1;
            }
            o->search[o->nsearch++] = dir;
        } else if (strncmp(a, "--mem-limit=", 12) == 0) {
            if (parse_size(a + 12, &o->mem_limit) != 0) {
                fprintf(stderr, "easyc: invalid --mem-limit value '%s'\n", a + 12);
                return -1;
            }
        } else if (strncmp(a, "--max-instructions=", 19) == 0) {
            if (parse_u64(a + 19, &o->max_instructions, NULL) != 0) {
                fprintf(stderr, "easyc: invalid --max-instructions value '%s'\n", a + 19);
                return -1;
            }
        } else if (strcmp(a, "--color") == 0) {
            o->color = 1;
        } else if (strcmp(a, "--no-color") == 0) {
            o->color = 0;
        } else if (strcmp(a, "--") == 0) {
            if (i + 1 < argc) o->file = argv[i + 1];
            return i + 2;
        } else if (a[0] == '-' && a[1] != '\0') {
            fprintf(stderr, "easyc: unknown or not yet supported option '%s'\n", a);
            return -1;
        } else {
            o->file = a;
            return i + 1;
        }
    }
    return i;
}

static int read_source(void *ud, const char *path, char **data, size_t *len) {
    (void)ud;
    return ec_host_read_file(path, data, len);
}

static void free_source(void *ud, char *data, size_t len) {
    (void)ud;
    (void)len;
    free(data);
}

/* Print diagnostics with source snippets: `src` is the main file's; other
 * files (imports) are read again as needed. */
static void print_diagnostics(ec_State *S, const char *file, const char *main_src,
                              size_t main_len, int color) {
    char stack_buf[1024];
    size_t n = 0, i;
    unsigned flags = color ? EC_FORMAT_COLOR : 0u;
    const ec_Diagnostic *d = ec_diagnostics(S, &n);
    char *other = NULL;       /* source of other_file */
    size_t other_len = 0;
    const char *other_file = NULL;

    for (i = 0; i < n; i++) {
        const char *src = main_src;
        size_t len = main_len, need;
        if (d[i].file && strcmp(d[i].file, file) != 0) {
            if (!other_file || strcmp(other_file, d[i].file) != 0) {
                free(other);
                other = NULL;
                other_len = 0;
                other_file = d[i].file;
                if (ec_host_read_file(other_file, &other, &other_len) != 0) other = NULL;
            }
            src = other;
            len = other ? other_len : 0;
        }
        need = ec_diagnostic_format(&d[i], src, len, flags, stack_buf, sizeof stack_buf);
        if (need < sizeof stack_buf) {
            fwrite(stack_buf, 1, need, stderr);
        } else {
            char *heap = (char *)malloc(need + 1);
            if (heap) {
                ec_diagnostic_format(&d[i], src, len, flags, heap, need + 1);
                fwrite(heap, 1, need, stderr);
                free(heap);
            } else {
                fwrite(stack_buf, 1, sizeof stack_buf - 1, stderr);
                fputc('\n', stderr);
            }
        }
    }
    free(other);
    ec_clear_diagnostics(S);
}

static int cmd_load(int argc, char **argv, int run) {
    Options o;
    ec_Config cfg;
    ec_State *S;
    ec_Module *m = NULL;
    ec_Status st;
    char *src = NULL;
    size_t len = 0;
    int color, rc;
    int rest = parse_options(argc, argv, &o);

    if (rest < 0) return EXIT_USAGE;
    if (!o.file) {
        fputs("easyc: no input file\n", stderr);
        usage(stderr);
        return EXIT_USAGE;
    }
    if (!run && rest < argc) {
        fputs("easyc: check takes exactly one file\n", stderr);
        return EXIT_USAGE;
    }

    if (ec_host_read_file(o.file, &src, &len) != 0) {
        fprintf(stderr, "easyc: cannot read '%s': %s\n", o.file, strerror(errno));
        return EXIT_NOINPUT;
    }

    ec_config_init(&cfg);
    cfg.memory_limit = o.mem_limit;
    cfg.instruction_limit = o.max_instructions;
    cfg.out = ec_host_write_stdout;
    cfg.err = ec_host_write_stderr;
    cfg.read_file = read_source;
    cfg.free_file = free_source;
    cfg.search_paths = o.search;
    cfg.nsearch_paths = o.nsearch;

    S = ec_new(&cfg);
    if (!S) {
        fputs("easyc: cannot create interpreter state (memory limit too small?)\n", stderr);
        free(src);
        return EXIT_SOFTWARE;
    }

    /* Scripts can tell which platform they run on: exactly one of these is true. */
    if (ec_declare(S,
#if defined(__wasi__) || defined(__EMSCRIPTEN__)
                   "const bool HOST_WINDOWS = false; const bool HOST_MACOS = false;"
                   "const bool HOST_LINUX = false; const bool HOST_WASM = true;"
#elif defined(_WIN32)
                   "const bool HOST_WINDOWS = true; const bool HOST_MACOS = false;"
                   "const bool HOST_LINUX = false; const bool HOST_WASM = false;"
#elif defined(__APPLE__)
                   "const bool HOST_WINDOWS = false; const bool HOST_MACOS = true;"
                   "const bool HOST_LINUX = false; const bool HOST_WASM = false;"
#else
                   "const bool HOST_WINDOWS = false; const bool HOST_MACOS = false;"
                   "const bool HOST_LINUX = true; const bool HOST_WASM = false;"
#endif
                   ) != EC_OK) {
        fputs("easyc: cannot create interpreter state (memory limit too small?)\n", stderr);
        ec_free(S);
        free(src);
        return EXIT_SOFTWARE;
    }

    color = o.color >= 0 ? o.color : ec_term_stderr_color();

    st = ec_load(S, o.file, src, len, &m);
    print_diagnostics(S, o.file, src, len, color);

    if (st != EC_OK) {
        rc = (st == EC_ERR_LOAD) ? EXIT_DATAERR : EXIT_SOFTWARE;
        if (st != EC_ERR_LOAD) fprintf(stderr, "easyc: load failed: %s\n", ec_status_name(st));
    } else if (!run) {
        rc = 0;
    } else {
        int code = 0;
        /* argv[rest..argc) are the program's arguments. */
        ec_set_args(S, argc - rest, (const char *const *)(argv + rest));
        st = ec_run_main(S, m, &code);
        if (st == EC_ERR_RUNTIME || st == EC_ERR_LIMIT || st == EC_ERR_MEMORY) {
            /* The runtime already wrote the message and stack trace to the
             * error sink; the matching diagnostics would only repeat it. */
            size_t n = 0;
            const ec_Diagnostic *d = ec_diagnostics(S, &n);
            int reported = 0;
            size_t i;
            for (i = 0; i < n; i++)
                if (d[i].line != 0) reported = 1;
            if (!reported) print_diagnostics(S, o.file, src, len, color);
            ec_clear_diagnostics(S);
        } else {
            print_diagnostics(S, o.file, src, len, color);
        }
        if (st == EC_OK) {
            rc = code;
        } else {
            if (st != EC_ERR_RUNTIME && st != EC_ERR_LIMIT && st != EC_ERR_MEMORY)
                fprintf(stderr, "easyc: %s\n", ec_status_name(st));
            rc = EXIT_SOFTWARE;
        }
    }

    fflush(stdout);
    ec_free(S);
    free(src);
    return rc;
}

int main(int argc, char **argv) {
    const char *cmd;

    if (argc < 2) {
        usage(stderr);
        return EXIT_USAGE;
    }
    cmd = argv[1];

    if (strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0 || strcmp(cmd, "help") == 0) {
        usage(stdout);
        return 0;
    }
    if (strcmp(cmd, "--version") == 0 || strcmp(cmd, "version") == 0) {
        printf("easyc %s\n", ec_version());
        return 0;
    }
    if (strcmp(cmd, "run") == 0) return cmd_load(argc - 2, argv + 2, 1);
    if (strcmp(cmd, "check") == 0) return cmd_load(argc - 2, argv + 2, 0);
    if (strcmp(cmd, "repl") == 0 || strcmp(cmd, "disasm") == 0) {
        fprintf(stderr, "easyc: '%s' is not implemented yet\n", cmd);
        return EXIT_SOFTWARE;
    }
    return cmd_load(argc - 1, argv + 1, 1); /* easyc <file.ec> [args...] */
}
