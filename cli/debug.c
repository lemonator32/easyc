/*
 * debug.c - `easyc debug`: a gdb-style command-line debugger built on the
 * library's debug hook (easyc.h, "Debugging").
 *
 * The program starts stopped at its first line. Everything happens inside
 * the hook: when an event should stop (a breakpoint, the end of a step, an
 * uncaught error, Ctrl-C), the hook prints where the program is and reads
 * commands until one resumes it.
 */
#include "debug.h"

#include "host/host.h"
#include "term.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_BREAKS 64

typedef struct Break {
    int         id;
    const char *file; /* the loaded file's name (owned by the state) */
    uint32_t    line;
    unsigned    hits;
} Break;

/* M_START: until main starts (the global initializers run above its frame). */
typedef enum Mode { M_START, M_CONTINUE, M_STEP, M_NEXT, M_FINISH } Mode;

typedef struct Dbg {
    ec_State   *S;
    Break       breaks[MAX_BREAKS];
    size_t      nbreaks;
    int         next_id;
    Mode        mode;
    size_t      depth0;     /* depth when a next or finish started */
    int         catch_all;  /* also stop on errors that a catch block handles */
    size_t      frame;      /* selected frame */
    const char *list_file;  /* where `list` continues */
    uint32_t    list_line;
    const char *last_fn;    /* where the last stop was, to show a header on change */
    size_t      last_depth;
    char        repeat[64]; /* command an empty line repeats */
} Dbg;

static int quitting;
static int echo; /* echo commands (input is not a terminal), for readable transcripts */

void ec_cli_debug_write_err(void *ud, const char *s, size_t n) {
    if (!quitting) ec_host_write_stderr(ud, s, n);
}

/* ---- source lines ------------------------------------------------------------------------ */

/* Line `line` (1-based) of a loaded file, without its newline; NULL if none. */
static const char *source_line(ec_State *S, const char *file, uint32_t line, size_t *len) {
    size_t n = 0, i = 0;
    const char *src = ec_debug_source(S, file, &n);
    uint32_t l = 1;
    if (!src || line == 0) return NULL;
    while (l < line && i < n) {
        if (src[i++] == '\n') l++;
    }
    if (l != line || i >= n) return NULL;
    *len = 0;
    while (i + *len < n && src[i + *len] != '\n' && src[i + *len] != '\r') (*len)++;
    return src + i;
}

static void show_line(ec_State *S, const char *file, uint32_t line, int mark) {
    size_t len = 0;
    const char *s = source_line(S, file, line, &len);
    if (!s) return;
    printf("%s%-5u %.*s\n", mark ? "=> " : "   ", (unsigned)line, (int)len, s);
}

/* A file name to show: the part after the last directory separator. */
static const char *short_name(const char *file) {
    const char *s = file, *p;
    for (p = file; *p; p++)
        if (*p == '/' || *p == '\\') s = p + 1;
    return s;
}

static void show_frame_header(ec_State *S, size_t level) {
    ec_FrameInfo fi;
    if (ec_debug_frame(S, level, &fi) != EC_OK) return;
    printf("#%u  %s (%s:%u)\n", (unsigned)level, fi.function, short_name(fi.file),
           (unsigned)fi.line);
}

static void show_frame(Dbg *d, size_t level) {
    ec_FrameInfo fi;
    if (ec_debug_frame(d->S, level, &fi) != EC_OK) return;
    show_frame_header(d->S, level);
    show_line(d->S, fi.file, fi.line, 1);
    d->list_file = fi.file;
    d->list_line = fi.line;
}

/* ---- commands ---------------------------------------------------------------------------- */

static void help(void) {
    fputs("Commands (an empty line repeats step, next, finish, continue or list):\n"
          "  s, step              run to the next line, entering calls\n"
          "  n, next              run to the next line in this function, over calls\n"
          "  finish, out          run until the current function returns\n"
          "  c, continue          run until a breakpoint, an error or the end\n"
          "  b, break [FILE:]LINE stop at a line (FILE defaults to the current one)\n"
          "  b, break FUNCTION    stop at the start of a function\n"
          "  delete [N]           remove breakpoint N (all without N)\n"
          "  info breakpoints     list breakpoints (also: breaks)\n"
          "  bt, backtrace        show the call stack (also: where)\n"
          "  up, down, frame N    select a frame for print, locals and list\n"
          "  p, print NAME        show a variable of the selected frame, or a global\n"
          "  locals               show the selected frame's variables (info locals)\n"
          "  globals              show the selected frame's file's globals (info globals)\n"
          "  l, list [LINE]       show source around the current line, or around LINE\n"
          "  catch                toggle stopping on errors that a catch block handles\n"
          "                       (uncaught errors always stop)\n"
          "  q, quit              stop the program and leave\n"
          "Ctrl-C while the program runs stops it at the next line.\n",
          stdout);
}

static const char *skip_ws(const char *s) {
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

/* Parse a whole decimal number (no sign); 0 if s is not one. */
static uint32_t parse_line(const char *s) {
    unsigned long v = 0;
    if (!*s) return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return 0;
        v = v * 10 + (unsigned long)(*s - '0');
        if (v > 0xFFFFFFFFul) return 0;
    }
    return (uint32_t)v;
}

static void add_break(Dbg *d, const char *arg) {
    const char *colon = strrchr(arg, ':');
    const char *file = NULL;
    uint32_t want, at;
    char path[512];
    ec_FrameInfo fi;
    if (!*arg) {
        fputs("usage: break [FILE:]LINE | break FUNCTION\n", stdout);
        return;
    }
    if (d->nbreaks == MAX_BREAKS) {
        fputs("too many breakpoints\n", stdout);
        return;
    }
    if (colon && parse_line(colon + 1)) {
        size_t n = (size_t)(colon - arg);
        if (n >= sizeof path) n = sizeof path - 1;
        memcpy(path, arg, n);
        path[n] = '\0';
        want = parse_line(colon + 1);
        at = ec_debug_code_line(d->S, path, want, &file);
        if (!at && !ec_debug_code_line(d->S, path, 1, NULL)) {
            printf("no loaded file '%s'\n", path);
            return;
        }
    } else if (parse_line(arg)) {
        want = parse_line(arg);
        if (ec_debug_frame(d->S, d->frame, &fi) != EC_OK) return;
        at = ec_debug_code_line(d->S, fi.file, want, &file);
    } else {
        want = 0;
        at = ec_debug_function_line(d->S, arg, &file);
        if (!at) {
            printf("no function '%s'\n", arg);
            return;
        }
    }
    if (!at) {
        printf("no code at or after line %u\n", (unsigned)want);
        return;
    }
    d->breaks[d->nbreaks].id = ++d->next_id;
    d->breaks[d->nbreaks].file = file;
    d->breaks[d->nbreaks].line = at;
    d->breaks[d->nbreaks].hits = 0;
    d->nbreaks++;
    printf("Breakpoint %d at %s:%u", d->next_id, short_name(file), (unsigned)at);
    if (want && want != at) printf(" (line %u has no code)", (unsigned)want);
    fputs("\n", stdout);
}

static void delete_break(Dbg *d, const char *arg) {
    size_t i;
    uint32_t id;
    if (!*arg) {
        printf("Deleted %u breakpoint%s\n", (unsigned)d->nbreaks, d->nbreaks == 1 ? "" : "s");
        d->nbreaks = 0;
        return;
    }
    id = parse_line(arg);
    for (i = 0; i < d->nbreaks; i++) {
        if ((uint32_t)d->breaks[i].id != id) continue;
        memmove(&d->breaks[i], &d->breaks[i + 1], (d->nbreaks - i - 1) * sizeof *d->breaks);
        d->nbreaks--;
        return;
    }
    printf("no breakpoint %s\n", arg);
}

static void list_breaks(const Dbg *d) {
    size_t i;
    if (!d->nbreaks) {
        fputs("No breakpoints.\n", stdout);
        return;
    }
    for (i = 0; i < d->nbreaks; i++) {
        const Break *b = &d->breaks[i];
        printf("%-3d %s:%u", b->id, short_name(b->file), (unsigned)b->line);
        if (b->hits) printf("  (hit %u time%s)", b->hits, b->hits == 1 ? "" : "s");
        fputs("\n", stdout);
    }
}

static void show_var(const ec_LocalInfo *v) {
    printf("%s = %.*s : %s\n", v->name, (int)v->value_len, v->value, v->type);
}

static void show_locals(Dbg *d, int globals) {
    ec_FrameInfo fi;
    uint32_t i, n;
    if (ec_debug_frame(d->S, d->frame, &fi) != EC_OK) return;
    n = globals ? fi.nglobals : fi.nlocals;
    if (!n) {
        fputs(globals ? "No globals.\n" : "No locals.\n", stdout);
        return;
    }
    for (i = 0; i < n; i++) {
        ec_LocalInfo v;
        ec_Status st = globals ? ec_debug_global(d->S, d->frame, i, &v)
                               : ec_debug_local(d->S, d->frame, i, &v);
        if (st == EC_OK) show_var(&v);
    }
}

static void print_var(Dbg *d, const char *name) {
    ec_FrameInfo fi;
    uint32_t i;
    ec_LocalInfo v;
    if (!*name) {
        fputs("usage: print NAME\n", stdout);
        return;
    }
    if (ec_debug_frame(d->S, d->frame, &fi) != EC_OK) return;
    /* The last one in scope is the visible one (inner blocks hide outer). */
    for (i = fi.nlocals; i-- > 0;) {
        if (ec_debug_local(d->S, d->frame, i, &v) == EC_OK && strcmp(v.name, name) == 0) {
            show_var(&v);
            return;
        }
    }
    for (i = 0; i < fi.nglobals; i++) {
        if (ec_debug_global(d->S, d->frame, i, &v) == EC_OK && strcmp(v.name, name) == 0) {
            show_var(&v);
            return;
        }
    }
    printf("no variable '%s' in scope\n", name);
}

static void list_source(Dbg *d, const char *arg) {
    uint32_t center, from, l;
    ec_FrameInfo fi;
    if (ec_debug_frame(d->S, d->frame, &fi) != EC_OK) return;
    if (*arg) {
        center = parse_line(arg);
        if (!center) {
            fputs("usage: list [LINE]\n", stdout);
            return;
        }
        d->list_file = fi.file;
        from = center > 5 ? center - 5 : 1;
    } else if (d->list_file && d->list_line) {
        from = d->list_line > 5 ? d->list_line - 5 : 1;
    } else {
        d->list_file = fi.file;
        from = fi.line > 5 ? fi.line - 5 : 1;
    }
    for (l = from; l < from + 10; l++) {
        size_t len;
        if (!source_line(d->S, d->list_file, l, &len)) break;
        show_line(d->S, d->list_file, l, strcmp(d->list_file, fi.file) == 0 && l == fi.line);
    }
    /* `list` again shows the next lines. */
    d->list_line = l + 5;
}

static void backtrace(Dbg *d) {
    size_t i, n = ec_debug_depth(d->S);
    for (i = 0; i < n; i++) {
        fputs(i == d->frame ? "> " : "  ", stdout);
        show_frame_header(d->S, i);
    }
}

static void select_frame(Dbg *d, size_t level) {
    if (level >= ec_debug_depth(d->S)) {
        fputs("no such frame\n", stdout);
        return;
    }
    d->frame = level;
    show_frame(d, level);
}

/* Read one command line into buf (without its newline). 0 at end of input. */
static int read_command(char *buf, size_t size) {
    for (;;) {
        size_t n;
        fputs("(edb) ", stdout);
        fflush(stdout);
        if (!fgets(buf, (int)size, stdin)) {
            if (ec_term_take_sigint()) {
                clearerr(stdin);
                fputs("\n", stdout);
                continue;
            }
            return 0;
        }
        n = strlen(buf);
        if (echo) {
            fputs(n && buf[n - 1] == '\n' ? buf : "\n", stdout);
            fflush(stdout);
        }
        if (n && buf[n - 1] != '\n' && !feof(stdin)) {
            int c;
            while ((c = getchar()) != EOF && c != '\n') {
            } /* too long: drop the rest */
        }
        while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) buf[--n] = '\0';
        return 1;
    }
}

/* Read and run commands until one resumes the program. */
static ec_DebugAction prompt(Dbg *d, size_t depth) {
    char buf[512];
    for (;;) {
        const char *cmd, *arg;
        char word[32];
        size_t wn = 0;
        if (!read_command(buf, sizeof buf)) {
            fputs("\n", stdout);
            quitting = 1;
            return EC_DEBUG_STOP; /* end of input: as quit */
        }
        cmd = skip_ws(buf);
        if (!*cmd) {
            if (!d->repeat[0]) continue;
            cmd = d->repeat;
        }
        while (cmd[wn] && cmd[wn] != ' ' && cmd[wn] != '\t' && wn + 1 < sizeof word) {
            word[wn] = cmd[wn];
            wn++;
        }
        word[wn] = '\0';
        arg = skip_ws(cmd + wn);
        d->repeat[0] = '\0';

        if (!strcmp(word, "s") || !strcmp(word, "step")) {
            d->mode = M_STEP;
            d->depth0 = depth;
            strcpy(d->repeat, "step");
            return EC_DEBUG_CONTINUE;
        } else if (!strcmp(word, "n") || !strcmp(word, "next")) {
            d->mode = M_NEXT;
            d->depth0 = depth;
            strcpy(d->repeat, "next");
            return EC_DEBUG_CONTINUE;
        } else if (!strcmp(word, "finish") || !strcmp(word, "out") || !strcmp(word, "fin")) {
            d->mode = M_FINISH;
            d->depth0 = depth;
            strcpy(d->repeat, "finish");
            return EC_DEBUG_CONTINUE;
        } else if (!strcmp(word, "c") || !strcmp(word, "continue") || !strcmp(word, "cont")) {
            d->mode = M_CONTINUE;
            strcpy(d->repeat, "continue");
            return EC_DEBUG_CONTINUE;
        } else if (!strcmp(word, "q") || !strcmp(word, "quit") || !strcmp(word, "kill")) {
            quitting = 1;
            return EC_DEBUG_STOP;
        } else if (!strcmp(word, "b") || !strcmp(word, "break")) {
            add_break(d, arg);
        } else if (!strcmp(word, "delete") || !strcmp(word, "d")) {
            delete_break(d, arg);
        } else if (!strcmp(word, "breaks") ||
                   (!strcmp(word, "info") && (!strcmp(arg, "breakpoints") || !strcmp(arg, "b")))) {
            list_breaks(d);
        } else if (!strcmp(word, "locals") || (!strcmp(word, "info") && !strcmp(arg, "locals"))) {
            show_locals(d, 0);
        } else if (!strcmp(word, "globals") ||
                   (!strcmp(word, "info") && !strcmp(arg, "globals"))) {
            show_locals(d, 1);
        } else if (!strcmp(word, "bt") || !strcmp(word, "backtrace") || !strcmp(word, "where")) {
            backtrace(d);
        } else if (!strcmp(word, "up")) {
            select_frame(d, d->frame + 1);
        } else if (!strcmp(word, "down")) {
            if (d->frame == 0) fputs("already at the innermost frame\n", stdout);
            else select_frame(d, d->frame - 1);
        } else if (!strcmp(word, "frame") || !strcmp(word, "f")) {
            if (!*arg) select_frame(d, d->frame);
            else if (parse_line(arg) || !strcmp(arg, "0")) select_frame(d, parse_line(arg));
            else fputs("usage: frame N\n", stdout);
        } else if (!strcmp(word, "p") || !strcmp(word, "print")) {
            print_var(d, arg);
        } else if (!strcmp(word, "l") || !strcmp(word, "list")) {
            list_source(d, arg);
            if (!*arg) strcpy(d->repeat, "list");
        } else if (!strcmp(word, "catch")) {
            d->catch_all = !d->catch_all;
            printf("Stopping on %s errors.\n", d->catch_all ? "all" : "uncaught");
        } else if (!strcmp(word, "h") || !strcmp(word, "help") || !strcmp(word, "?")) {
            help();
        } else {
            printf("unknown command '%s' (try 'help')\n", word);
        }
        fflush(stdout);
    }
}

/* ---- the hook ---------------------------------------------------------------------------- */

static ec_DebugAction hook(ec_State *S, const ec_DebugInfo *info, void *ud) {
    Dbg *d = (Dbg *)ud;
    const Break *hit = NULL;
    int stop = 0, interrupted = ec_term_take_sigint();
    size_t i;
    (void)S;

    if (info->event == EC_DEBUG_ERROR) {
        if (info->caught && !d->catch_all && !interrupted) return EC_DEBUG_CONTINUE;
        printf("Error raised: %s%s\n", info->message,
               info->caught ? " (a catch block will handle it)" : " (uncaught)");
        stop = 1;
    } else if (info->event == EC_DEBUG_RETURN) {
        /* Back in a caller, mid-line: steps that left their function stop. */
        if (interrupted) {
            fputs("Interrupted.\n", stdout);
            stop = 1;
        } else if ((d->mode == M_STEP || d->mode == M_NEXT || d->mode == M_FINISH) &&
                   info->depth < d->depth0) {
            stop = 1;
        }
    } else {
        for (i = 0; i < d->nbreaks; i++) {
            Break *b = &d->breaks[i];
            if (b->line == info->line && strcmp(b->file, info->file) == 0) {
                b->hits++;
                hit = b;
                break;
            }
        }
        if (hit) {
            printf("Breakpoint %d, ", hit->id);
            stop = 2;
        } else if (interrupted) {
            fputs("Interrupted.\n", stdout);
            stop = 1;
        } else {
            switch (d->mode) {
            case M_STEP: stop = 1; break;
            case M_NEXT: stop = info->depth <= d->depth0; break;
            case M_FINISH: stop = info->depth < d->depth0; break;
            case M_START: stop = info->depth == 1; break;
            case M_CONTINUE: break;
            }
        }
    }
    if (!stop) return EC_DEBUG_CONTINUE;

    d->mode = M_CONTINUE;
    d->frame = 0;
    /* A header when the function changes (or always, for breakpoints). */
    if (stop == 2 || info->event == EC_DEBUG_ERROR || info->function != d->last_fn ||
        info->depth != d->last_depth)
        printf("%s (%s:%u)\n", info->function, short_name(info->file), (unsigned)info->line);
    show_line(S, info->file, info->line, 1);
    d->list_file = info->file;
    d->list_line = info->line;
    d->last_fn = info->function;
    d->last_depth = info->depth;
    return prompt(d, info->depth);
}

ec_Status ec_cli_debug(ec_State *S, ec_Module *m, int *exit_code) {
    Dbg *d = (Dbg *)calloc(1, sizeof *d);
    ec_Status st;
    if (!d) return EC_ERR_MEMORY;
    d->S = S;
    d->mode = M_START;
    echo = !ec_term_stdin_tty();
    quitting = 0;
    if (ec_term_stdin_tty())
        printf("EasyC %s debugger - 'help' for commands. Stopped at the start of main.\n",
               ec_version());
    ec_set_debug_hook(S, hook, d);
    /* Ctrl-C only sets a flag (the hook stops at the next line), since the
     * script is not marked as running (ec_term_set_running). */
    ec_term_catch_interrupt(S);
    st = ec_run_main(S, m, exit_code);
    ec_set_debug_hook(S, NULL, NULL);
    fflush(stdout);
    if (quitting) {
        /* Leaving is not a failure of the program: no error, exit code 0. */
        fputs("Program stopped.\n", stdout);
        ec_clear_diagnostics(S);
        *exit_code = 0;
        st = EC_OK;
    } else if (st == EC_OK) {
        printf("Program exited with code %d.\n", *exit_code);
    }
    free(d);
    return st;
}
