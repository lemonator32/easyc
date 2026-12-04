/*
 * main.c - the `easyc` command-line tool.
 *
 * Uses only the public API (include/easyc.h) plus the optional host helpers.
 */
#include "debug.h"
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
#define MAX_DEFINES      64

typedef struct Options {
    const char *file;
    const char *search[MAX_SEARCH_PATHS]; /* -I */
    size_t      nsearch;
    const char *defines[MAX_DEFINES]; /* -D NAME[=VALUE] */
    size_t      ndefines;
    size_t      mem_limit;
    uint64_t    max_instructions;
    int         color; /* -1 = auto */
    int         no_io;
    int         gc_stress;
    int         json;      /* check: diagnostics as JSON on stdout */
    const char *name;      /* --name: the file name of source read from stdin */
    int         debug;     /* debug: compile debug info; quiet error sink on quit */
} Options;

static void usage(FILE *f) {
    fputs("usage: easyc <file.ec> [args...]          run a program\n"
          "       easyc run [options] <file.ec> [args...]\n"
          "       easyc check [options] <file.ec>   parse and type-check only\n"
          "       easyc repl [options]              interactive session (:help inside)\n"
          "       easyc disasm [options] <file.ec> [function]   show compiled bytecode\n"
          "       easyc debug [options] <file.ec> [args...]   run under the debugger\n"
          "       easyc --version | --help\n"
          "\n"
          "options:\n"
          "  -I DIR                  also look for imported files in DIR (repeatable)\n"
          "  -D NAME[=VALUE]         declare constant NAME (true if no value; int, long,\n"
          "                          double, bool or string by VALUE's form; repeatable)\n"
          "  --no-io                 no file access (imports fail) and print output discarded\n"
          "  --gc-stress             collect garbage at every allocation (slow; debugging)\n"
          "  --mem-limit=SIZE        cap interpreter memory (e.g. 64M; suffixes K, M, G)\n"
          "  --max-instructions=N    cap executed instructions\n"
          "  --color, --no-color     force or disable colored diagnostics\n"
          "  --json                  check: write diagnostics to stdout as JSON\n"
          "  --name=PATH             with file '-' (standard input): the file's name in\n"
          "                          diagnostics; imports are found next to it\n",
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

static char *define_decl(const char *def);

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
    o->ndefines = 0;
    o->no_io = 0;
    o->gc_stress = 0;
    o->json = 0;
    o->name = NULL;
    o->debug = 0;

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
        } else if (strncmp(a, "-D", 2) == 0) {
            const char *def = a[2] ? a + 2 : (i + 1 < argc ? argv[++i] : NULL);
            if (!def || !def[0]) {
                fputs("easyc: -D needs NAME or NAME=VALUE\n", stderr);
                return -1;
            }
            if (o->ndefines == MAX_DEFINES) {
                fputs("easyc: too many -D definitions\n", stderr);
                return -1;
            }
            {
                char *decl = define_decl(def); /* reports a bad name or value now */
                if (!decl) return -1;
                free(decl);
            }
            o->defines[o->ndefines++] = def;
        } else if (strcmp(a, "--no-io") == 0) {
            o->no_io = 1;
        } else if (strcmp(a, "--gc-stress") == 0) {
            o->gc_stress = 1;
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
        } else if (strcmp(a, "--json") == 0) {
            o->json = 1;
        } else if (strncmp(a, "--name=", 7) == 0) {
            if (!a[7]) {
                fputs("easyc: --name needs a path\n", stderr);
                return -1;
            }
            o->name = a + 7;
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

/* Print diagnostics with source snippets: `src` is the main file's (with
 * file NULL: the REPL input's); other files (imports) are read again as
 * needed. */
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
        int mine = !d[i].file || (file ? strcmp(d[i].file, file) == 0
                                       : strncmp(d[i].file, "<input:", 7) == 0);
        if (!mine) {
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

/* A state configured from the options, with the HOST_* constants declared.
 * NULL (after a message) on failure. */
/* ---- -D NAME[=VALUE] ------------------------------------------------------------------- */

static int is_ident(const char *s, size_t n) {
    size_t i;
    if (n == 0) return 0;
    for (i = 0; i < n; i++) {
        char c = s[i];
        int alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        if (!alpha && !(i > 0 && c >= '0' && c <= '9')) return 0;
    }
    return 1;
}

/* The declaration for one -D, malloc'ed; NULL after printing an error. */
static char *define_decl(const char *def) {
    const char *eq = strchr(def, '=');
    size_t nlen = eq ? (size_t)(eq - def) : strlen(def);
    const char *v = eq ? eq + 1 : NULL;
    const char *digits;
    size_t cap, o, i;
    char *out;

    if (!is_ident(def, nlen)) {
        fprintf(stderr, "easyc: -D %s: '%.*s' is not a valid name\n", def, (int)nlen, def);
        return NULL;
    }
    cap = 64 + nlen + (v ? 4 * strlen(v) : 0);
    out = (char *)malloc(cap);
    if (!out) {
        fputs("easyc: out of memory\n", stderr);
        return NULL;
    }
    if (!v || strcmp(v, "true") == 0 || strcmp(v, "false") == 0) {
        snprintf(out, cap, "const bool %.*s = %s;", (int)nlen, def, v ? v : "true");
        return out;
    }

    /* A number if it looks like one, else a string. */
    digits = v + (*v == '-' || *v == '+');
    if ((*digits >= '0' && *digits <= '9') || (*digits == '.' && digits[1] >= '0' && digits[1] <= '9')) {
        char *end;
        long long iv;
        double dv;
        errno = 0;
        iv = strtoll(v, &end, digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X') ? 16 : 10);
        if (*end == '\0') {
            if (errno == ERANGE) {
                fprintf(stderr, "easyc: -D %s: integer out of range\n", def);
                free(out);
                return NULL;
            }
            snprintf(out, cap, "const %s %.*s = %lld;",
                     (iv < -2147483647LL - 1 || iv > 2147483647LL) ? "long" : "int", (int)nlen,
                     def, iv);
            return out;
        }
        errno = 0;
        dv = strtod(v, &end);
        if (*end == '\0') {
            if (errno == ERANGE && (dv > 1.0 || dv < -1.0)) {
                fprintf(stderr, "easyc: -D %s: number out of range\n", def);
                free(out);
                return NULL;
            }
            snprintf(out, cap, "const double %.*s = %.17g;", (int)nlen, def, dv);
            /* %.17g may print "1" for 1.0: keep it a double literal. */
            if (!strpbrk(out + 14 + nlen, ".eEn")) {
                size_t k = strlen(out) - 1; /* the ';' */
                memcpy(out + k, ".0;", 4);
            }
            return out;
        }
    }

    o = (size_t)snprintf(out, cap, "const string %.*s = \"", (int)nlen, def);
    for (i = 0; v[i]; i++) {
        unsigned char c = (unsigned char)v[i];
        if (c == '"' || c == '\\') {
            out[o++] = '\\';
            out[o++] = (char)c;
        } else if (c == '\n') {
            out[o++] = '\\';
            out[o++] = 'n';
        } else if (c == '\t') {
            out[o++] = '\\';
            out[o++] = 't';
        } else if (c < 0x20 || c == 0x7F) {
            o += (size_t)snprintf(out + o, cap - o, "\\x%02x", c);
        } else {
            out[o++] = (char)c;
        }
    }
    memcpy(out + o, "\";", 3);
    return out;
}

/* Declare every -D. Returns 0, or -1 after printing errors. */
static int apply_defines(ec_State *S, const Options *opts) {
    size_t i;
    for (i = 0; i < opts->ndefines; i++) {
        char *decl = define_decl(opts->defines[i]);
        ec_Status st;
        if (!decl) return -1;
        st = ec_declare(S, decl);
        free(decl);
        if (st != EC_OK) {
            size_t n = 0, k;
            const ec_Diagnostic *d = ec_diagnostics(S, &n);
            fprintf(stderr, "easyc: -D %s: ", opts->defines[i]);
            for (k = 0; k < n && d[k].severity != EC_SEV_ERROR; k++) {}
            fprintf(stderr, "%s\n", k < n ? d[k].message : ec_status_name(st));
            ec_clear_diagnostics(S);
            return -1;
        }
    }
    return 0;
}

static ec_State *new_state(const Options *opts) {
    ec_Config cfg;
    ec_State *S;
    ec_config_init(&cfg);
    cfg.memory_limit = opts->mem_limit;
    cfg.instruction_limit = opts->max_instructions;
    cfg.out = ec_host_write_stdout;
    cfg.err = ec_host_write_stderr;
    cfg.read_file = read_source;
    cfg.free_file = free_source;
    cfg.search_paths = opts->search;
    cfg.nsearch_paths = opts->nsearch;
    cfg.gc_stress = opts->gc_stress;
    if (opts->debug) {
        cfg.debug_info = 1;
        cfg.err = ec_cli_debug_write_err;
    }
    if (opts->no_io) {
        cfg.out = NULL;       /* print output is discarded */
        cfg.read_file = NULL; /* imports cannot be read */
        cfg.free_file = NULL;
    }

    S = ec_new(&cfg);
    if (!S) {
        fputs("easyc: cannot create interpreter state (memory limit too small?)\n", stderr);
        return NULL;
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
        return NULL;
    }
    if (apply_defines(S, opts) != 0) {
        ec_free(S);
        return NULL;
    }
    return S;
}

/* ---- --json ---------------------------------------------------------------------------- */

static void json_string(FILE *f, const char *s) {
    fputc('"', f);
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') fprintf(f, "\\%c", c);
        else if (c == '\n') fputs("\\n", f);
        else if (c == '\t') fputs("\\t", f);
        else if (c == '\r') fputs("\\r", f);
        else if (c < 0x20) fprintf(f, "\\u%04x", c);
        else fputc(c, f);
    }
    fputc('"', f);
}

/* {"file": ..., "ok": bool, "diagnostics": [{"severity", "file", "line", "col",
 * "endLine", "endCol", "message"}]} on one line. Positions are 1-based and
 * columns count Unicode code points; 0 means unknown, and endLine 0 a point. */
static void print_json(ec_State *S, const char *file, int ok) {
    static const char *const sev[] = {"error", "warning", "note"};
    size_t n = 0, i;
    const ec_Diagnostic *d = ec_diagnostics(S, &n);
    fputs("{\"file\":", stdout);
    json_string(stdout, file);
    printf(",\"ok\":%s,\"diagnostics\":[", ok ? "true" : "false");
    for (i = 0; i < n; i++) {
        printf("%s{\"severity\":\"%s\",\"file\":", i ? "," : "",
               (unsigned)d[i].severity < 3 ? sev[d[i].severity] : "error");
        if (d[i].file) json_string(stdout, d[i].file);
        else json_string(stdout, file);
        printf(",\"line\":%u,\"col\":%u,\"endLine\":%u,\"endCol\":%u,\"message\":",
               (unsigned)d[i].line, (unsigned)d[i].col, (unsigned)d[i].end_line,
               (unsigned)d[i].end_col);
        json_string(stdout, d[i].message);
        fputc('}', stdout);
    }
    fputs("]}\n", stdout);
    ec_clear_diagnostics(S);
}

/* Read all of standard input. */
static int read_stdin(char **data, size_t *len) {
    size_t cap = 4096, n = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) return -1;
    for (;;) {
        size_t got;
        if (n == cap) {
            char *nb;
            cap *= 2;
            nb = (char *)realloc(buf, cap);
            if (!nb) {
                free(buf);
                return -1;
            }
            buf = nb;
        }
        got = fread(buf + n, 1, cap - n, stdin);
        n += got;
        if (got == 0) break;
    }
    if (ferror(stdin)) {
        free(buf);
        return -1;
    }
    *data = buf;
    *len = n;
    return 0;
}

enum { MODE_CHECK, MODE_RUN, MODE_DISASM, MODE_DEBUG };

static int cmd_load(int argc, char **argv, int mode) {
    Options o;
    ec_State *S;
    ec_Module *m = NULL;
    ec_Status st;
    char *src = NULL;
    size_t len = 0;
    int color, rc;
    int rest = parse_options(argc, argv, &o);

    if (rest < 0) return EXIT_USAGE;
    o.debug = mode == MODE_DEBUG;
    if (!o.file) {
        fputs("easyc: no input file\n", stderr);
        usage(stderr);
        return EXIT_USAGE;
    }
    if (mode == MODE_CHECK && rest < argc) {
        fputs("easyc: check takes exactly one file\n", stderr);
        return EXIT_USAGE;
    }
    if (mode == MODE_DISASM && rest + 1 < argc) {
        fputs("easyc: disasm takes a file and at most one function name\n", stderr);
        return EXIT_USAGE;
    }
    if (o.json && mode != MODE_CHECK) {
        fputs("easyc: --json is only supported by check\n", stderr);
        return EXIT_USAGE;
    }

    if (mode == MODE_DEBUG && strcmp(o.file, "-") == 0) {
        fputs("easyc: debug reads its commands from standard input: pass a file\n", stderr);
        return EXIT_USAGE;
    }
    if (strcmp(o.file, "-") == 0) {
        /* An editor's unsaved buffer: the source comes from stdin, named by --name. */
        if (read_stdin(&src, &len) != 0) {
            fputs("easyc: cannot read standard input\n", stderr);
            return EXIT_NOINPUT;
        }
        o.file = o.name ? o.name : "<stdin>";
    } else {
        if (o.name) {
            fputs("easyc: --name is only used with '-' (standard input)\n", stderr);
            return EXIT_USAGE;
        }
        if (ec_host_read_file(o.file, &src, &len) != 0) {
            if (o.json) {
                /* Still a JSON answer, so editors need no second parser. */
                fputs("{\"file\":", stdout);
                json_string(stdout, o.file);
                fputs(",\"ok\":false,\"diagnostics\":[{\"severity\":\"error\",\"file\":", stdout);
                json_string(stdout, o.file);
                fputs(",\"line\":0,\"col\":0,\"endLine\":0,\"endCol\":0,\"message\":", stdout);
                {
                    char msg[512];
                    snprintf(msg, sizeof msg, "cannot read '%s': %s", o.file, strerror(errno));
                    json_string(stdout, msg);
                }
                fputs("}]}\n", stdout);
            }
            fprintf(stderr, "easyc: cannot read '%s': %s\n", o.file, strerror(errno));
            return EXIT_NOINPUT;
        }
    }

    S = new_state(&o);
    if (!S) {
        free(src);
        return EXIT_SOFTWARE;
    }

    color = o.color >= 0 ? o.color : ec_term_stderr_color();

    st = ec_load(S, o.file, src, len, &m);
    if (o.json) print_json(S, o.file, st == EC_OK);
    else print_diagnostics(S, o.file, src, len, color);

    if (st != EC_OK) {
        rc = (st == EC_ERR_LOAD) ? EXIT_DATAERR : EXIT_SOFTWARE;
        if (st != EC_ERR_LOAD) fprintf(stderr, "easyc: load failed: %s\n", ec_status_name(st));
    } else if (mode == MODE_CHECK) {
        rc = 0;
    } else if (mode == MODE_DISASM) {
        /* The listing goes to stdout even with --no-io. */
        st = ec_disassemble(S, m, rest < argc ? argv[rest] : NULL, ec_host_write_stdout, NULL);
        print_diagnostics(S, o.file, src, len, color);
        rc = st == EC_OK ? 0 : EXIT_DATAERR;
    } else {
        int code = 0;
        /* argv[rest..argc) are the program's arguments. */
        ec_set_args(S, argc - rest, (const char *const *)(argv + rest));
        if (mode == MODE_DEBUG) {
            st = ec_cli_debug(S, m, &code);
        } else {
            ec_term_catch_interrupt(S);
            ec_term_set_running(1);
            st = ec_run_main(S, m, &code);
            ec_term_set_running(0);
        }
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

/* ---- repl -------------------------------------------------------------------------------- */

typedef struct Line {
    char  *data;
    size_t len, cap;
} Line;

static int line_append(Line *l, const char *s, size_t n) {
    if (l->len + n + 1 > l->cap) {
        size_t ncap = l->cap ? l->cap : 256;
        char *nd;
        while (ncap < l->len + n + 1) ncap *= 2;
        nd = (char *)realloc(l->data, ncap);
        if (!nd) return -1;
        l->data = nd;
        l->cap = ncap;
    }
    memcpy(l->data + l->len, s, n);
    l->len += n;
    l->data[l->len] = '\0';
    return 0;
}

/* Read one line (with its newline) into l. 0 at end of input, -1 if
 * interrupted (Ctrl-C), 1 otherwise. */
static int read_line(Line *l) {
    char buf[1024];
    l->len = 0;
    for (;;) {
        size_t n;
        if (!fgets(buf, sizeof buf, stdin)) {
            if (ec_term_take_sigint()) {
                clearerr(stdin);
                return -1;
            }
            return l->len ? 1 : 0;
        }
        n = strlen(buf);
        if (line_append(l, buf, n) != 0) return 0;
        if (n && buf[n - 1] == '\n') return 1;
    }
}

static void repl_help(void) {
    fputs("Enter declarations, statements or an expression; declarations stay visible\n"
          "and an expression's value is shown with its type. Unfinished input (open\n"
          "brackets, a trailing operator) continues on the next line.\n"
          "\n"
          "  :help            show this help\n"
          "  :quit            leave (also Ctrl-D)\n"
          "  :type EXPR       show the type of EXPR without evaluating it\n"
          "  :load FILE       load FILE's declarations into the session\n"
          "  :reset           forget everything declared so far\n"
          "  :limits          show memory use and limits\n"
          "  :time INPUT      evaluate INPUT and show how long it took\n"
          "  :disasm FUNC     show the bytecode of function FUNC\n"
          "\n"
          "Ctrl-C stops a running evaluation or discards unfinished input.\n",
          stdout);
}

/* Report the outcome of one evaluation. */
static void repl_report(ec_State *S, ec_Status st, const ec_EvalResult *r, const char *src,
                        size_t len, int color) {
    if (st == EC_ERR_RUNTIME || st == EC_ERR_LIMIT || st == EC_ERR_MEMORY) {
        /* The runtime already wrote the message and trace to stderr. */
        size_t n = 0, i;
        const ec_Diagnostic *d = ec_diagnostics(S, &n);
        int reported = 0;
        for (i = 0; i < n; i++)
            if (d[i].line != 0) reported = 1;
        if (!reported) print_diagnostics(S, NULL, src, len, color);
        ec_clear_diagnostics(S);
        return;
    }
    print_diagnostics(S, NULL, src, len, color);
    if (st == EC_OK && r && r->has_value) {
        fwrite(r->value, 1, r->value_len, stdout);
        printf(" : %s\n", r->type);
    } else if (st != EC_OK && st != EC_ERR_LOAD) {
        fprintf(stderr, "easyc: %s\n", ec_status_name(st));
    }
}

static ec_Status repl_eval(ec_Session *sess, const char *src, size_t len, ec_EvalResult *r) {
    ec_Status st;
    ec_term_set_running(1);
    st = ec_session_eval(sess, src, len, r);
    ec_term_set_running(0);
    return st;
}

static const char *skip_space(const char *s) {
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

/* Run a meta-command. Returns 0 to stop the session. */
static int repl_command(ec_State *S, ec_Session *sess, const Options *o, char *line, int color) {
    char *cmd = line + 1, *arg;
    size_t n = strlen(cmd);
    while (n && (cmd[n - 1] == '\n' || cmd[n - 1] == '\r' || cmd[n - 1] == ' ')) cmd[--n] = '\0';
    arg = cmd;
    while (*arg && *arg != ' ' && *arg != '\t') arg++;
    if (*arg) *arg++ = '\0';
    arg = (char *)skip_space(arg);

    if (strcmp(cmd, "q") == 0 || strcmp(cmd, "quit") == 0 || strcmp(cmd, "exit") == 0) return 0;
    if (strcmp(cmd, "h") == 0 || strcmp(cmd, "help") == 0 || strcmp(cmd, "?") == 0) {
        repl_help();
    } else if (strcmp(cmd, "type") == 0 || strcmp(cmd, "t") == 0) {
        char type[256];
        if (!*arg) {
            fputs("usage: :type EXPR\n", stderr);
        } else if (ec_session_type(sess, arg, strlen(arg), type, sizeof type) == EC_OK) {
            printf("%s\n", type);
        }
        print_diagnostics(S, NULL, arg, strlen(arg), color);
    } else if (strcmp(cmd, "load") == 0 || strcmp(cmd, "l") == 0) {
        ec_Status st;
        if (!*arg) {
            fputs("usage: :load FILE\n", stderr);
            return 1;
        }
        ec_term_set_running(1);
        st = ec_session_load(sess, arg);
        ec_term_set_running(0);
        repl_report(S, st, NULL, NULL, 0, color);
    } else if (strcmp(cmd, "reset") == 0) {
        ec_session_reset(sess);
        puts("session reset");
    } else if (strcmp(cmd, "limits") == 0) {
        printf("memory: %lu bytes in use, %lu peak", (unsigned long)ec_memory_used(S),
               (unsigned long)ec_memory_peak(S));
        if (o->mem_limit) printf(", limit %lu", (unsigned long)o->mem_limit);
        printf("\ninstructions per evaluation: ");
        if (o->max_instructions) printf("%llu\n", (unsigned long long)o->max_instructions);
        else puts("unlimited");
    } else if (strcmp(cmd, "disasm") == 0) {
        if (!*arg) {
            fputs("usage: :disasm FUNC\n", stderr);
            return 1;
        }
        ec_session_disassemble(sess, arg, ec_host_write_stdout, NULL);
        print_diagnostics(S, NULL, NULL, 0, color);
    } else if (strcmp(cmd, "time") == 0) {
        ec_EvalResult r;
        ec_Status st;
        double t0;
        if (!*arg) {
            fputs("usage: :time INPUT\n", stderr);
            return 1;
        }
        t0 = ec_term_now_ms();
        st = repl_eval(sess, arg, strlen(arg), &r);
        if (st == EC_INCOMPLETE) {
            fputs("error: :time needs a complete input on one line\n", stderr);
            return 1;
        }
        repl_report(S, st, &r, arg, strlen(arg), color);
        printf("time: %.3f ms\n", ec_term_now_ms() - t0);
    } else {
        fprintf(stderr, "unknown command ':%s' (try :help)\n", cmd);
    }
    return 1;
}

static int cmd_repl(int argc, char **argv) {
    Options o;
    ec_State *S;
    ec_Session *sess;
    Line line = {NULL, 0, 0}, input = {NULL, 0, 0};
    int tty = ec_term_stdin_tty(), color, rest = parse_options(argc, argv, &o);

    if (rest < 0) return EXIT_USAGE;
    if (o.file) {
        fputs("easyc: repl takes no file (use :load FILE inside)\n", stderr);
        return EXIT_USAGE;
    }
    S = new_state(&o);
    if (!S) return EXIT_SOFTWARE;
    sess = ec_session_new(S);
    if (!sess) {
        ec_free(S);
        return EXIT_SOFTWARE;
    }
    color = o.color >= 0 ? o.color : ec_term_stderr_color();
    ec_term_catch_interrupt(S);
    if (tty) printf("EasyC %s - :help for help, :quit to leave\n", ec_version());

    for (;;) {
        int rd;
        if (tty) {
            fputs(input.len ? "... " : "> ", stdout);
            fflush(stdout);
        }
        rd = read_line(&line);
        if (rd < 0) { /* Ctrl-C: drop unfinished input */
            if (tty) fputs("\n", stdout);
            input.len = 0;
            continue;
        }
        if (rd == 0) {
            if (input.len) fputs("error: unfinished input at end of file\n", stderr);
            if (tty) fputs("\n", stdout);
            break;
        }
        if (!input.len && skip_space(line.data)[0] == ':') {
            if (!repl_command(S, sess, &o, (char *)skip_space(line.data), color)) break;
            fflush(stdout);
            continue;
        }
        if (line_append(&input, line.data, line.len) != 0) break;
        {
            ec_EvalResult r;
            ec_Status st = repl_eval(sess, input.data, input.len, &r);
            if (st == EC_INCOMPLETE) continue;
            repl_report(S, st, &r, input.data, input.len, color);
            input.len = 0;
            fflush(stdout);
        }
    }

    free(line.data);
    free(input.data);
    ec_session_free(sess);
    ec_free(S);
    return 0;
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
    if (strcmp(cmd, "run") == 0) return cmd_load(argc - 2, argv + 2, MODE_RUN);
    if (strcmp(cmd, "check") == 0) return cmd_load(argc - 2, argv + 2, MODE_CHECK);
    if (strcmp(cmd, "disasm") == 0) return cmd_load(argc - 2, argv + 2, MODE_DISASM);
    if (strcmp(cmd, "repl") == 0) return cmd_repl(argc - 2, argv + 2);
    if (strcmp(cmd, "debug") == 0) return cmd_load(argc - 2, argv + 2, MODE_DEBUG);
    return cmd_load(argc - 1, argv + 1, MODE_RUN); /* easyc <file.ec> [args...] */
}
