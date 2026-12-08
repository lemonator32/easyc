/*
 * load.c - ec_load: finding, parsing, checking and compiling the files of a
 * program (spec 9).
 *
 * A load starts from one source and follows its imports:
 *   1. a quick lexical scan of each file finds its imports and exported type
 *      names; each import is resolved to a file (a file already loaded by
 *      this state is reused, not read again);
 *   2. each file is parsed, knowing the type names its imports export;
 *   3. all files are checked together, each with its own top-level scope;
 *   4. each new file is compiled into its own module.
 * Files compiled by an earlier load are checked again for their
 * declarations (other files may use them), but keep their module, globals
 * and state.
 */
#include "api/embed.h"
#include "api/state.h"
#include "compile/compile.h"
#include "front/parser.h"
#include "sema/check.h"

#include <string.h>

#define MAX_TRIED 4

typedef struct LoadFile {
    const char *file;   /* identifier (arena) */
    const char *src;
    size_t      len;
    char       *owned;  /* read_file buffer, given back with free_file */
    size_t      owned_len;
    ec_Module  *reused; /* compiled by an earlier load */
    int         layered; /* a REPL layer (front/ast.h) */
    ec_Prescan  scan;
    size_t     *imports; /* indices into the load's files, one per scan.imports */
    ec_Ast      ast;
} LoadFile;

typedef struct Loader {
    ec_State *S;
    ec_Arena *arena;
    ec_Interns *interns;
    EC_VEC(LoadFile) files;
    int failed;
    int err; /* out of memory */
    int syntax_error; /* the first file did not parse */
    int line0;        /* number the first file's lines from 0 */
    int decls_only;   /* the first file may not contain top-level statements */
} Loader;

/* ---- paths ----------------------------------------------------------------------------- */

static int is_sep(char c) {
    return c == '/' || c == '\\';
}

static int is_absolute(const char *p) {
    return is_sep(p[0]) ||
           (((p[0] >= 'a' && p[0] <= 'z') || (p[0] >= 'A' && p[0] <= 'Z')) && p[1] == ':');
}

/* Lexical normalization: '\\' becomes '/', "." and empty components go,
 * "x/.." cancels. A leading '/' or drive ("C:") is kept. */
static char *normalize(ec_Arena *ar, const char *p) {
    size_t n = strlen(p), i = 0, o = 0, root = 0;
    char *out = (char *)ec_arena_alloc(ar, n + 2);
    if (!out) return NULL;
    if (n >= 2 && p[1] == ':' && !is_sep(p[0])) {
        out[o++] = p[0];
        out[o++] = ':';
        i = 2;
    }
    if (i < n && is_sep(p[i])) {
        out[o++] = '/';
        i++;
    }
    root = o;
    while (i < n) {
        size_t start = i, len;
        while (i < n && !is_sep(p[i])) i++;
        len = i - start;
        if (i < n) i++; /* the separator */
        if (len == 0 || (len == 1 && p[start] == '.')) continue;
        if (len == 2 && p[start] == '.' && p[start + 1] == '.') {
            /* drop the previous component unless it is ".." too */
            size_t k = o;
            while (k > root && out[k - 1] != '/') k--;
            if (o > root && !(o - k == 2 && out[k] == '.' && out[k + 1] == '.')) {
                o = k > root ? k - 1 : root;
                continue;
            }
            if (root && o == root) continue; /* "/.." is "/" */
        }
        if (o > root) out[o++] = '/';
        memcpy(out + o, p + start, len);
        o += len;
    }
    if (o == 0) out[o++] = '.';
    out[o] = '\0';
    return out;
}

/* dir (of a file identifier, may be "") joined with path, normalized. */
static char *join(ec_Arena *ar, const char *dir, size_t dirlen, const char *path, int add_ext) {
    size_t plen = strlen(path);
    char *buf = (char *)ec_arena_alloc(ar, dirlen + plen + 5);
    size_t o = 0;
    if (!buf) return NULL;
    if (dirlen && !is_absolute(path)) {
        memcpy(buf, dir, dirlen);
        o = dirlen;
        buf[o++] = '/';
    }
    memcpy(buf + o, path, plen);
    o += plen;
    if (add_ext) {
        memcpy(buf + o, ".ec", 3);
        o += 3;
    }
    buf[o] = '\0';
    return normalize(ar, buf);
}

/* Length of the directory part of a file identifier: "a/b.ec" -> 1 ("a"),
 * "/b.ec" -> 1 ("/"), "b.ec" -> 0. */
static size_t dir_len(const char *file) {
    size_t n = strlen(file);
    while (n > 0 && !is_sep(file[n - 1])) n--;
    if (n == 1) return 1; /* the root */
    return n > 0 ? n - 1 : 0;
}

/* Does the last component of path lack an extension? (Names in angle
 * brackets, like the REPL's "<input:3>", are never files.) */
static int needs_ext(const char *path) {
    const char *base = path, *p;
    if (path[0] == '<') return 0;
    for (p = path; *p; p++)
        if (is_sep(*p)) base = p + 1;
    return strchr(base, '.') == NULL;
}

/* ---- files ----------------------------------------------------------------------------- */

static int same_file(Loader *L, const char *a, const char *norm_b) {
    const char *na = normalize(L->arena, a);
    if (!na) {
        L->err = 1;
        return 0;
    }
    return strcmp(na, norm_b) == 0;
}

static long find_loaded(Loader *L, const char *id) {
    size_t i;
    for (i = 0; i < L->files.count; i++)
        if (same_file(L, L->files.items[i].file, id)) return (long)i;
    return -1;
}

static ec_Module *find_module(Loader *L, const char *id) {
    ec_Module *m;
    for (m = L->S->modules; m; m = m->next)
        if (same_file(L, m->file, id)) return m;
    return NULL;
}

static long add_file(Loader *L, const char *file, const char *src, size_t len, char *owned,
                     ec_Module *reused) {
    LoadFile f;
    memset(&f, 0, sizeof f);
    f.file = ec_arena_strndup(L->arena, file, strlen(file));
    f.src = src;
    f.len = len;
    f.owned = owned;
    f.owned_len = len;
    f.reused = reused;
    f.layered = reused && reused->layered;
    if (!f.file) {
        L->err = 1;
    } else {
        EC_VEC_PUSH(&L->S->alloc, &L->files, f, &L->err);
        if (!L->err) return (long)L->files.count - 1;
    }
    if (owned && L->S->free_file) L->S->free_file(L->S->file_ud, owned, len);
    return -1;
}

static long add_module(Loader *L, ec_Module *m) {
    long i;
    for (i = 0; i < (long)L->files.count; i++)
        if (L->files.items[i].reused == m) return i;
    return add_file(L, m->file, m->src, m->srclen, NULL, m);
}

/* Try one candidate identifier: a file of this load, a loaded module, or a
 * readable file. Returns its index, -1 if it does not exist, -2 on error. */
static long try_candidate(Loader *L, const char *id) {
    ec_State *S = L->S;
    long i = find_loaded(L, id);
    ec_Module *m;
    char *data = NULL;
    size_t len = 0;
    if (i >= 0) return i;
    m = find_module(L, id);
    if (m) return add_module(L, m);
    if (L->err) return -2;
    if (!S->read_file || S->read_file(S->file_ud, id, &data, &len) != 0 || (!data && len))
        return -1;
    i = add_file(L, id, data ? data : "", len, data, NULL);
    return i >= 0 ? i : -2;
}

static void import_error(Loader *L, const LoadFile *f, const ec_ImportRef *r, const char *fmt,
                         const char *a, const char *b) {
    ec_diag_add(&L->S->diags, EC_SEV_ERROR, f->file, r->span.start.line, r->span.start.col,
                r->span.end.line, r->span.end.col, fmt, a, b);
    L->failed = 1;
}

/* Resolve import r of file fi. Returns the file index, or -1. */
static long resolve_import(Loader *L, size_t fi, const ec_ImportRef *r) {
    ec_State *S = L->S;
    const char *tried[MAX_TRIED];
    size_t ntried = 0, i;
    int ext;
    long found;
    char list[600];

    if (r->len == 0 || strlen(r->path) != r->len) {
        import_error(L, &L->files.items[fi], r, "invalid import path%s%s", "", "");
        return -1;
    }
    ext = needs_ext(r->path);
    for (i = 0; i <= S->nsearch_paths; i++) {
        const char *dir;
        size_t dlen;
        char *id;
        if (i == 0) {
            dir = L->files.items[fi].file;
            dlen = dir_len(dir);
        } else {
            if (is_absolute(r->path)) break;
            dir = S->search_paths[i - 1];
            dlen = strlen(dir);
        }
        id = join(L->arena, dir, dlen, r->path, ext);
        if (!id) {
            L->err = 1;
            return -1;
        }
        found = try_candidate(L, id);
        if (found >= 0) return found;
        if (found == -2) return -1;
        if (ntried < MAX_TRIED) tried[ntried++] = id;
    }
    if (!S->read_file) {
        import_error(L, &L->files.items[fi], r,
                     "cannot import '%s': file access is disabled (no ec_Config.read_file)%s",
                     r->path, "");
        return -1;
    }
    list[0] = '\0';
    for (i = 0; i < ntried; i++) {
        size_t n = strlen(list);
        if (n + strlen(tried[i]) + 8 >= sizeof list) break;
        memcpy(list + n, i ? ", '" : "'", i ? 3 : 1);
        n += i ? 3 : 1;
        memcpy(list + n, tried[i], strlen(tried[i]));
        n += strlen(tried[i]);
        list[n++] = '\'';
        list[n] = '\0';
    }
    import_error(L, &L->files.items[fi], r, "cannot find imported file '%s' (looked for %s)",
                 r->path, list);
    return -1;
}

/* Scan every file of the load, adding the files it imports. */
static void collect(Loader *L) {
    size_t fi;
    for (fi = 0; fi < L->files.count && !L->err; fi++) {
        LoadFile *f = &L->files.items[fi];
        size_t k, n;
        if (ec_prescan(L->arena, L->interns, f->file, f->src, f->len, f->layered, &f->scan) != 0) {
            L->err = 1;
            return;
        }
        n = f->scan.nimports;
        if (!n) continue;
        f->imports = (size_t *)ec_arena_alloc(L->arena, n * sizeof *f->imports);
        if (!f->imports) {
            L->err = 1;
            return;
        }
        for (k = 0; k < n && !L->err; k++) {
            long j;
            f = &L->files.items[fi]; /* the vector may have moved */
            if (f->reused && f->reused->ndeps == n) {
                /* a compiled file imports what it imported then */
                j = add_module(L, f->reused->deps[k]);
            } else {
                ec_ImportRef r = f->scan.imports[k];
                j = resolve_import(L, fi, &r);
            }
            f = &L->files.items[fi];
            f->imports[k] = j < 0 ? (size_t)-1 : (size_t)j;
        }
    }
}

/* Parse every file; each sees the type names its imports export. */
static int parse_all(Loader *L, const ec_Ast *host) {
    ec_State *S = L->S;
    EC_VEC(const char *) types = {NULL, 0, 0};
    size_t fi, k, j;
    int ok = 1;
    for (fi = 0; fi < L->files.count && !L->err; fi++) {
        LoadFile *f = &L->files.items[fi];
        types.count = 0;
        for (k = 0; k < f->scan.nimports; k++) {
            const LoadFile *t = &L->files.items[f->imports[k]];
            for (j = 0; j < t->scan.ntypes; j++)
                EC_VEC_PUSH(&S->alloc, &types, t->scan.types[j], &L->err);
        }
        if (ec_parse(L->arena, L->interns, &S->diags, f->file, f->src, f->len, host, types.items,
                     types.count, fi == 0 && L->line0 ? 0 : 1,
                     fi == 0 && L->decls_only ? EC_PARSE_DECLS_ONLY : 0, &f->ast) != 0) {
            ok = 0;
            if (fi == 0) L->syntax_error = 1;
        }
        f->ast.layered = f->layered;
        for (k = 0; k < f->ast.ndecls; k++) f->ast.decls[k]->unit = (int)fi;
        f->ast.reused = f->reused != NULL;
        f->ast.module = f->reused;
        f->ast.nimports = f->scan.nimports;
        if (f->scan.nimports) {
            f->ast.imports =
                (ec_Ast **)ec_arena_alloc(L->arena, f->scan.nimports * sizeof *f->ast.imports);
            if (!f->ast.imports) L->err = 1;
        }
    }
    /* The vector no longer moves: link the imports. */
    for (fi = 0; fi < L->files.count && !L->err; fi++) {
        LoadFile *f = &L->files.items[fi];
        for (k = 0; k < f->ast.nimports; k++)
            f->ast.imports[k] = &L->files.items[f->imports[k]].ast;
    }
    EC_VEC_FREE(&S->alloc, &types);
    if (L->err) L->arena->oom = 1;
    return ok && !L->arena->oom ? 0 : -1;
}

/* The type name __repl_typeof gave in `export string __repl_run() { return
 * __repl_typeof(...); }` (api/session.c). */
static void find_typeof(const ec_Ast *ast, char *buf, size_t n) {
    size_t i;
    if (!buf || !n) return;
    buf[0] = '\0';
    for (i = 0; i < ast->ndecls; i++) {
        const ec_Decl *d = ast->decls[i];
        const ec_Stmt *body, *ret;
        const ec_Expr *e;
        if (d->kind != D_FUNC || strcmp(d->name, "__repl_run") != 0) continue;
        body = d->u.func.body;
        if (!body || body->kind != S_BLOCK || body->u.block.count == 0) continue;
        ret = body->u.block.items[0];
        if (ret->kind != S_RETURN || !ret->u.ret.value) continue;
        e = ret->u.ret.value;
        if (e->cv.kind == CV_STR) {
            size_t k = e->cv.slen < n - 1 ? e->cv.slen : n - 1;
            memcpy(buf, e->cv.s, k);
            buf[k] = '\0';
        }
    }
}

ec_Status ec_load(ec_State *S, const char *name, const char *src, size_t len, ec_Module **out) {
    return ec_load_ex(S, name, src, len, 0, out, NULL, NULL, 0);
}

ec_Status ec_load_ex(ec_State *S, const char *name, const char *src, size_t len, int flags,
                     ec_Module **out, int *syntax_error, char *type_buf, size_t type_n) {
    ec_Arena arena;
    ec_Interns interns;
    ec_Ast host;
    Loader L;
    ec_Ast **asts = NULL;
    ec_Module **mods = NULL;
    const char **srcs = NULL;
    size_t *lens = NULL;
    ec_Status st = EC_OK;
    size_t errors_before, i, n;
    int compiled = 0, checked_only = 0;

    if (out) *out = NULL;
    if (syntax_error) *syntax_error = 0;
    if (!S || (!src && len)) return EC_ERR_ARG;
    if (!name) name = "<input>";
    if (!src) src = "";

    errors_before = S->diags.error_count;
    S->alloc.limit_hit = 0;
    ec_arena_init(&arena, &S->alloc);
    ec_interns_init(&interns, &arena);
    memset(&L, 0, sizeof L);
    L.S = S;
    L.arena = &arena;
    L.interns = &interns;
    L.line0 = (flags & EC_LOAD_LINE0) != 0;
    L.decls_only = (flags & EC_LOAD_DECLS_ONLY) != 0;

    if (add_file(&L, name, src, len, NULL, NULL) == 0)
        L.files.items[0].layered = (flags & EC_LOAD_LAYER) != 0;
    collect(&L);
    if (L.err) arena.oom = 1;
    n = L.files.count;

    /* The host's declarations (types, constants, native functions) are
     * visible in every file. */
    if (!L.failed && !arena.oom && ec_parse_host_decls(S, &arena, &interns, &host) == 0 &&
        !arena.oom && parse_all(&L, &host) == 0) {
        asts = (ec_Ast **)ec_arena_alloc(&arena, n * sizeof *asts);
        mods = (ec_Module **)ec_arena_alloc(&arena, n * sizeof *mods);
        srcs = (const char **)ec_arena_alloc(&arena, n * sizeof *srcs);
        lens = (size_t *)ec_arena_alloc(&arena, n * sizeof *lens);
        if (asts && mods && srcs && lens) {
            for (i = 0; i < n; i++) {
                asts[i] = &L.files.items[i].ast;
                srcs[i] = L.files.items[i].src;
                lens[i] = L.files.items[i].len;
            }
            if (ec_check(&arena, &interns, &S->diags, &host, asts, n) == 0 && !arena.oom) {
                if (flags & EC_LOAD_CHECK_ONLY) {
                    find_typeof(asts[0], type_buf, type_n);
                    checked_only = 1;
                } else if (ec_compile(S, &host, asts, n, srcs, lens, mods) == 0) {
                    compiled = 1;
                }
            }
        }
    }
    if (syntax_error) *syntax_error = L.syntax_error;
    if (arena.oom || (!compiled && !checked_only && S->alloc.limit_hit)) {
        st = EC_ERR_MEMORY;
    } else if ((!compiled && !checked_only) || S->diags.error_count > errors_before) {
        st = EC_ERR_LOAD;
    }

    for (i = 0; compiled && st == EC_OK && i < n; i++)
        if (!asts[i]->reused && ec_make_functions(S, mods[i]) != 0) st = EC_ERR_MEMORY;

    if (compiled) {
        if (st != EC_OK) {
            for (i = 0; i < n; i++)
                if (!asts[i]->reused) ec_module_free(S, mods[i]);
        } else {
            /* The state owns the new modules. */
            for (i = 0; i < n; i++) {
                if (asts[i]->reused) continue;
                mods[i]->next = S->modules;
                S->modules = mods[i];
            }
            if (out) *out = mods[0];
        }
    }

    for (i = 0; i < L.files.count; i++) {
        LoadFile *f = &L.files.items[i];
        if (f->owned && S->free_file) S->free_file(S->file_ud, f->owned, f->owned_len);
    }
    EC_VEC_FREE(&S->alloc, &L.files);
    ec_interns_free(&interns);
    ec_arena_free(&arena);

    if (st == EC_ERR_MEMORY)
        ec_diag_add(&S->diags, EC_SEV_ERROR, name, 0, 0, 0, 0,
                    "out of memory while loading (memory limit exceeded)");
    return st;
}
