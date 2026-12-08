/*
 * session.c - REPL sessions (ec_session_*): layered session modules
 * (plan 6).
 *
 * Every input that declares something becomes a module, a "layer", named
 * "<input:N>". Later inputs import all earlier layers (and the files those
 * imported), in order; layers are loaded as REPL layers (front/ast.h), so
 * all their declarations are exported and a later layer's names hide an
 * earlier one's instead of being ambiguous. The list of what later inputs
 * import is the session's "chain".
 *
 * An input is tried as declarations, then as one expression, then as
 * statements; the first that parses is used. Statements are wrapped in
 *     export void __repl_run() { ... }
 * and an expression in
 *     export string __repl_run() { return __repl_show((...)); }
 * whose result is "TYPE\nVALUE" (vm/show.c); assignments and ++/-- show
 * nothing. The wrapper's head and the
 * imports share the generated line 0, so the input's own lines keep their
 * numbers. Inputs that only run code do not join the chain.
 */
#include "api/embed.h"
#include "api/state.h"
#include "vm/vm.h"

#include <stdio.h>
#include <string.h>

typedef EC_VEC(char) Text;

struct ec_Session {
    ec_State *S;
    EC_VEC(char *) chain; /* names later inputs import, oldest first */
    unsigned next;        /* number of the next input */
    Text      result;     /* "TYPE\0VALUE" of the last expression */
};

ec_Session *ec_session_new(ec_State *S) {
    ec_Session *sess;
    if (!S) return NULL;
    sess = (ec_Session *)ec_mem_alloc(&S->alloc, sizeof *sess);
    if (!sess) return NULL;
    memset(sess, 0, sizeof *sess);
    sess->S = S;
    sess->next = 1;
    return sess;
}

void ec_session_reset(ec_Session *sess) {
    size_t i;
    if (!sess) return;
    for (i = 0; i < sess->chain.count; i++) ec_mem_free_str(&sess->S->alloc, sess->chain.items[i]);
    sess->chain.count = 0;
}

void ec_session_free(ec_Session *sess) {
    ec_Alloc *A;
    if (!sess) return;
    A = &sess->S->alloc;
    ec_session_reset(sess);
    EC_VEC_FREE(A, &sess->chain);
    EC_VEC_FREE(A, &sess->result);
    ec_mem_free(A, sess, sizeof *sess);
}

/* ---- input completeness ------------------------------------------------------------------ */

static int is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

/* Could more input still complete this one? */
static int input_complete(const char *s, size_t n) {
    long depth = 0;
    size_t i = 0;
    char last = 0, prev = 0;
    while (i < n) {
        char c = s[i];
        if (c == '/' && i + 1 < n && s[i + 1] == '/') {
            while (i < n && s[i] != '\n') i++;
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) i++;
            if (i + 1 >= n) return 0; /* unterminated comment */
            i += 2;
            continue;
        }
        if (c == '"' || c == '\'') {
            i++;
            while (i < n && s[i] != c && s[i] != '\n') {
                if (s[i] == '\\') i++;
                i++;
            }
            if (i >= n) return 0; /* unterminated (a newline inside is an error instead) */
            i++;
            prev = last;
            last = c;
            continue;
        }
        if (c == '(' || c == '[' || c == '{') depth++;
        else if (c == ')' || c == ']' || c == '}') depth--;
        if (!is_space(c)) {
            prev = last;
            last = c;
        }
        i++;
    }
    if (depth > 0) return 0;
    if (last && strchr("+-*/%&|^<>=!,?.~:", last)) {
        if ((last == '+' || last == '-') && prev == last) return 1; /* x++ */
        return 0;
    }
    return 1;
}

/* ---- source building ----------------------------------------------------------------------- */

static int text_put(ec_Session *sess, Text *t, const char *s, size_t n) {
    int err = 0;
    EC_VEC_RESERVE(&sess->S->alloc, t, t->count + n + 1, &err);
    if (err) return -1;
    memcpy(t->items + t->count, s, n);
    t->count += n;
    t->items[t->count] = '\0';
    return 0;
}

static int text_puts(ec_Session *sess, Text *t, const char *s) {
    return text_put(sess, t, s, strlen(s));
}

/* Line 0: `import "...";` for each chain entry, then `head`. */
static int build(ec_Session *sess, Text *t, const char *head, const char *src, size_t len,
                 const char *tail) {
    size_t i, k;
    t->count = 0;
    for (i = 0; i < sess->chain.count; i++) {
        const char *name = sess->chain.items[i];
        if (text_puts(sess, t, "import \"")) return -1;
        for (k = 0; name[k]; k++) {
            if ((name[k] == '"' || name[k] == '\\') && text_put(sess, t, "\\", 1)) return -1;
            if (text_put(sess, t, name + k, 1)) return -1;
        }
        if (text_puts(sess, t, "\"; ")) return -1;
    }
    if (text_puts(sess, t, head) || text_puts(sess, t, "\n") || text_put(sess, t, src, len) ||
        text_puts(sess, t, tail))
        return -1;
    return 0;
}

/* Add name to the end of the chain (moving it there if present). */
static int chain_add(ec_Session *sess, const char *name) {
    size_t i;
    char *copy;
    int err = 0;
    for (i = 0; i < sess->chain.count; i++) {
        if (strcmp(sess->chain.items[i], name) == 0) {
            copy = sess->chain.items[i];
            memmove(sess->chain.items + i, sess->chain.items + i + 1,
                    (sess->chain.count - i - 1) * sizeof *sess->chain.items);
            sess->chain.items[sess->chain.count - 1] = copy;
            return 0;
        }
    }
    copy = ec_mem_strdup(&sess->S->alloc, name);
    if (!copy) return -1;
    EC_VEC_PUSH(&sess->S->alloc, &sess->chain, copy, &err);
    if (err) {
        ec_mem_free_str(&sess->S->alloc, copy);
        return -1;
    }
    return 0;
}

/* A new layer joins the chain after the files it imported itself (its
 * imports after the first `nprefix`, which were the chain). */
static ec_Status join_chain(ec_Session *sess, ec_Module *m, size_t nprefix) {
    uint32_t i;
    for (i = (uint32_t)nprefix; i < m->ndeps; i++)
        if (m->deps[i] != m && chain_add(sess, m->deps[i]->file) != 0) return EC_ERR_MEMORY;
    return chain_add(sess, m->file) != 0 ? EC_ERR_MEMORY : EC_OK;
}

/* Run a layer's initializers (as a suspendable run). */
static ec_Status run_init(ec_State *S, ec_Module *m) {
    ec_Status st = ec_vm_init(S, m);
    if (st == EC_YIELD) {
        S->susp = SUSP_MAIN;
        S->susp_exit = NULL;
    }
    return st;
}

/* Position of the first error diagnostic from index `from` (0 if none). */
static unsigned long first_error(const ec_State *S, size_t from) {
    size_t i;
    for (i = from; i < S->diags.count; i++) {
        const ec_Diagnostic *d = &S->diags.items[i];
        if (d->severity == EC_SEV_ERROR) return (unsigned long)d->line * 100000ul + d->col;
    }
    return 0;
}

static int usable(ec_Session *sess, const char *what) {
    ec_State *S = sess->S;
    if (S->in_native) {
        ec_diag_add(&S->diags, EC_SEV_ERROR, NULL, 0, 0, 0, 0,
                    "%s cannot be used inside a native function", what);
        return 0;
    }
    return !ec_suspended_check(S, NULL, what);
}

/* ---- evaluation -------------------------------------------------------------------------------- */

enum { AS_DECLS, AS_EXPR, AS_STMTS };

static ec_Status attempt(ec_Session *sess, int how, const char *name, const char *src,
                         size_t len, ec_Module **m, int *syntax) {
    static const char *const heads[] = {"", "export string __repl_run() { return __repl_show((",
                                        "export void __repl_run() {"};
    static const char *const tails[] = {"\n;\n", "\n)); }\n", "\n;\n}\n"};
    Text t = {NULL, 0, 0};
    ec_Status st;
    if (build(sess, &t, heads[how], src, len, tails[how]) != 0) {
        EC_VEC_FREE(&sess->S->alloc, &t);
        return EC_ERR_MEMORY;
    }
    /* Declarations only: statements and expressions get the wrappers above,
     * so expressions show their values. */
    st = ec_load_ex(sess->S, name, t.items, t.count,
                    EC_LOAD_LAYER | EC_LOAD_LINE0 | (how == AS_DECLS ? EC_LOAD_DECLS_ONLY : 0), m,
                    syntax, NULL, 0);
    EC_VEC_FREE(&sess->S->alloc, &t);
    return st;
}

static ec_Status keep_result(ec_Session *sess, const char *s, size_t n, ec_EvalResult *out) {
    const char *nl = (const char *)memchr(s, '\n', n);
    size_t tl = nl ? (size_t)(nl - s) : n;
    sess->result.count = 0;
    if (text_put(sess, &sess->result, s, n) != 0) return EC_ERR_MEMORY;
    sess->result.items[tl] = '\0'; /* "TYPE\0VALUE" */
    if (out) {
        out->type = sess->result.items;
        out->value = sess->result.items + (nl ? tl + 1 : tl);
        out->value_len = nl ? n - tl - 1 : 0;
        out->has_value = strcmp(out->type, "void") != 0;
    }
    return EC_OK;
}

ec_Status ec_session_eval(ec_Session *sess, const char *src, size_t len, ec_EvalResult *out) {
    ec_State *S;
    char name[32];
    size_t mark, nprefix, n = len, i;
    unsigned long decl_err = 0, stmt_err;
    ec_Module *m = NULL;
    ec_Status st;
    int syntax = 0;

    if (out) memset(out, 0, sizeof *out);
    if (!sess || (!src && len)) return EC_ERR_ARG;
    S = sess->S;
    if (!src) src = "";
    if (!input_complete(src, len)) return EC_INCOMPLETE;
    for (i = 0; i < len && is_space(src[i]); i++) {
    }
    if (i == len) return EC_OK;
    if (!usable(sess, "ec_session_eval")) return EC_ERR_ARG;

    snprintf(name, sizeof name, "<input:%u>", sess->next++);
    nprefix = sess->chain.count;
    mark = S->diags.count;

    /* Declarations: they join the chain once their initializers have run. */
    st = attempt(sess, AS_DECLS, name, src, len, &m, &syntax);
    if (st == EC_OK) {
        st = run_init(S, m);
        if (st == EC_OK || st == EC_YIELD) {
            ec_Status jst = join_chain(sess, m, nprefix);
            if (jst != EC_OK) return jst;
        }
        return st;
    }
    if (!syntax) return st;
    decl_err = first_error(S, mark);
    ec_diag_truncate(&S->diags, mark);

    /* One expression (without its trailing semicolons). */
    while (n > 0 && (is_space(src[n - 1]) || src[n - 1] == ';')) n--;
    if (n > 0) {
        st = attempt(sess, AS_EXPR, name, src, n, &m, &syntax);
        if (st == EC_OK) {
            st = ec_call(S, m, "__repl_run", 0);
            if (st == EC_OK) {
                size_t slen = 0;
                const char *s = ec_to_string(S, -1, &slen);
                st = keep_result(sess, s ? s : "", s ? slen : 0, out);
                ec_pop(S, 1);
            }
            return st;
        }
        if (!syntax) return st;
        ec_diag_truncate(&S->diags, mark);
    }

    /* Statements. */
    st = attempt(sess, AS_STMTS, name, src, len, &m, &syntax);
    if (st == EC_OK) return ec_call(S, m, "__repl_run", 0);
    if (syntax) {
        /* Neither parses: report the reading that got further. */
        stmt_err = first_error(S, mark);
        if (decl_err > stmt_err) {
            ec_diag_truncate(&S->diags, mark);
            st = attempt(sess, AS_DECLS, name, src, len, &m, &syntax);
            if (st == EC_OK) { /* cannot happen: it did not parse before */
                st = EC_ERR_LOAD;
            }
        }
    }
    return st;
}

ec_Status ec_session_type(ec_Session *sess, const char *expr, size_t len, char *buf,
                          size_t buf_size) {
    char name[32];
    char type[256];
    Text t = {NULL, 0, 0};
    ec_Status st;
    size_t n = len;
    if (buf && buf_size) buf[0] = '\0';
    if (!sess || (!expr && len)) return EC_ERR_ARG;
    if (!expr) expr = "";
    while (n > 0 && (is_space(expr[n - 1]) || expr[n - 1] == ';')) n--;
    if (!usable(sess, "ec_session_type")) return EC_ERR_ARG;
    snprintf(name, sizeof name, "<input:%u>", sess->next++);
    if (build(sess, &t, "export string __repl_run() { return __repl_typeof((", expr, n,
              "\n)); }\n") != 0) {
        EC_VEC_FREE(&sess->S->alloc, &t);
        return EC_ERR_MEMORY;
    }
    type[0] = '\0';
    st = ec_load_ex(sess->S, name, t.items, t.count,
                    EC_LOAD_LAYER | EC_LOAD_LINE0 | EC_LOAD_CHECK_ONLY, NULL, NULL, type,
                    sizeof type);
    EC_VEC_FREE(&sess->S->alloc, &t);
    if (st == EC_OK && buf && buf_size) snprintf(buf, buf_size, "%s", type);
    return st;
}

ec_Status ec_session_load(ec_Session *sess, const char *path) {
    ec_State *S;
    char *data = NULL;
    size_t len = 0;
    ec_Module *m = NULL;
    ec_Status st;
    if (!sess || !path) return EC_ERR_ARG;
    S = sess->S;
    if (!usable(sess, "ec_session_load")) return EC_ERR_ARG;
    if (!S->read_file) {
        ec_diag_add(&S->diags, EC_SEV_ERROR, path, 0, 0, 0, 0,
                    "cannot load files: file access is disabled (no ec_Config.read_file)");
        return EC_ERR_LOAD;
    }
    if (S->read_file(S->file_ud, path, &data, &len) != 0 || (!data && len)) {
        ec_diag_add(&S->diags, EC_SEV_ERROR, path, 0, 0, 0, 0, "cannot read '%s'", path);
        return EC_ERR_LOAD;
    }
    st = ec_load_ex(S, path, data ? data : "", len, EC_LOAD_LAYER, &m, NULL, NULL, 0);
    if (data && S->free_file) S->free_file(S->file_ud, data, len);
    if (st != EC_OK) return st;
    st = run_init(S, m);
    if (st == EC_OK || st == EC_YIELD) {
        ec_Status jst = join_chain(sess, m, 0);
        if (jst != EC_OK) return jst;
    }
    return st;
}

ec_Status ec_session_disassemble(ec_Session *sess, const char *name, ec_WriteFn out, void *ud) {
    ec_State *S;
    size_t i;
    if (!sess || !name) return EC_ERR_ARG;
    S = sess->S;
    /* The newest declaration wins, as for inputs. */
    for (i = sess->chain.count; i-- > 0;) {
        const ec_Module *m;
        for (m = S->modules; m; m = m->next) {
            uint32_t k;
            if (strcmp(m->file, sess->chain.items[i]) != 0) continue;
            for (k = 0; k < m->nfuncs; k++)
                if ((int32_t)k != m->init_index && strcmp(m->funcs[k].name, name) == 0)
                    return ec_disassemble(S, m, name, out, ud);
            break; /* the newest module of that name is the one imported */
        }
    }
    ec_diag_add(&S->diags, EC_SEV_ERROR, NULL, 0, 0, 0, 0, "no function '%s' in the session",
                name);
    return EC_ERR_ARG;
}
