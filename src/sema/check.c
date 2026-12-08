/*
 * check.c - name resolution, type checking and constant folding.
 *
 * Passes:
 *   1. declare every top-level name (order-independent, spec 5)
 *   2. resolve struct layouts, enums, typedefs and function signatures
 *   3. check global initializers (textual order) and function bodies
 *
 * Modules (spec 9): every file of a load is checked together, each with its
 * own top-level scope. A name resolves to a local, then the file's own
 * declarations, then the host's, then the exports of the files it imports,
 * then the built-ins. Declarations resolved on demand (types, `auto`
 * globals, constants) are resolved in the scope of the file declaring them.
 *
 * Globals whose type or value is needed early (`auto` globals, constants used
 * in array sizes, enum members) are resolved on demand, with cycle detection.
 */
#include "sema/check.h"

#include "core/ckd.h"
#include "core/fmt.h"
#include "core/ptrmap.h"
#include "core/vec.h"
#include "vm/stdlib.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define MAX_ERRORS 100

typedef struct LocalEntry {
    const char *name;
    ec_Sym     *sym;
} LocalEntry;

typedef struct Target {
    ec_Stmt    *stmt;
    const char *label;
    int         is_loop;
} Target;

/* Goto checking: every braced block, case body and unbraced statement body
 * the checker is inside, outermost first. */
typedef struct BlockEnt {
    const void    *id;
    const ec_Stmt *braced;  /* nearest enclosing S_BLOCK (defer scope) */
    ec_Stmt      **items;
    size_t         nitems;
    size_t         item;    /* index of the item being checked */
} BlockEnt;

typedef struct JumpRec {
    ec_Stmt        *stmt;   /* the goto, or the labeled statement */
    const void    **ids;    /* block chain */
    size_t         *idx;    /* item index at each level */
    BlockEnt       *ents;   /* label records: copies of the chain entries */
    size_t          depth;
} JumpRec;

/* A file of the load and its top-level scope. */
typedef struct Unit {
    ec_Ast   *ast;
    ec_PtrMap own;      /* its own top-level names */
    ec_PtrMap imported; /* exports of the files it imports (ambiguous names: placeholders) */
} Unit;

typedef struct Checker {
    ec_Arena    *arena;
    ec_Alloc    *A;
    ec_Interns  *in;
    ec_DiagList *diags;
    const char  *file;

    ec_Type     *ty;      /* builtin types, indexed by kind (arena: outlive the checker) */
    ec_Type     *error_ty;    /* struct error */
    ec_Type     *sb_ty;       /* struct StringBuilder */
    ec_Type     *bb_ty;       /* struct BytesBuilder */
    ec_Type     *arena_ty;    /* Arena: a built-in handle type (docs/ARENAS.md) */
    ec_PtrMap    host;        /* the host's declarations: interned name -> ec_Sym */
    Unit        *units;
    size_t       nunits;
    Unit        *unit;        /* the file being checked (NULL: host declarations) */
    ec_PtrMap    builtins;    /* built-in functions, types and constants (hidden by globals) */

    EC_VEC(LocalEntry) locals;
    EC_VEC(size_t)     scopes;  /* locals.count at each scope start */
    EC_VEC(Target)     targets; /* enclosing loops and switches */
    EC_VEC(BlockEnt)   blocks;  /* goto checking */
    EC_VEC(JumpRec)    labels;  /* labeled statements of the current function */
    EC_VEC(JumpRec)    gotos;   /* goto statements of the current function */

    int      direct_in_block;   /* the statement being checked is an item of a { } block */
    int      defer_depth;       /* inside a deferred statement */
    size_t   defer_targets;     /* targets.count when the innermost defer started */

    ec_Sym  *cur_func;
    ec_Type *cur_ret;
    /* Checking a top-level statement (top-level code): where it starts.
     * Globals of the same file declared after it are not initialized yet. */
    int      top_stmt;
    ec_Pos   top_pos;
    int      errors;
    int      vec_err;
} Checker;

/* ---- diagnostics ------------------------------------------------------------ */

static void verr(Checker *C, ec_Severity sev, ec_Span sp, const char *fmt, va_list ap) {
    if (sev == EC_SEV_ERROR) {
        C->errors++;
        if (C->errors > MAX_ERRORS) return;
    } else if (C->errors > MAX_ERRORS) {
        return;
    }
    ec_diag_addv(C->diags, sev, C->file, sp.start.line, sp.start.col, sp.end.line, sp.end.col, fmt,
                 ap);
}

static void error_at(Checker *C, ec_Span sp, const char *fmt, ...) EC_PRINTF_LIKE(3, 4);
static void error_at(Checker *C, ec_Span sp, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    verr(C, EC_SEV_ERROR, sp, fmt, ap);
    va_end(ap);
}

static void note_at(Checker *C, ec_Span sp, const char *fmt, ...) EC_PRINTF_LIKE(3, 4);
static void note_at(Checker *C, ec_Span sp, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    verr(C, EC_SEV_NOTE, sp, fmt, ap);
    va_end(ap);
}

/* The file a declaration came from (host declarations have their own). */
static const char *decl_file(const Checker *C, const ec_Decl *d) {
    return d && d->file ? d->file : C->file;
}

/* Switch to the scope of the file declaring d, to resolve it on demand. */
typedef struct Saved {
    Unit       *unit;
    const char *file;
} Saved;

static Saved enter_decl(Checker *C, const ec_Decl *d) {
    Saved sv;
    sv.unit = C->unit;
    sv.file = C->file;
    if (d) {
        C->unit = d->unit >= 0 && (size_t)d->unit < C->nunits ? &C->units[d->unit] : NULL;
        C->file = decl_file(C, d);
    }
    return sv;
}

static void leave_decl(Checker *C, Saved sv) {
    C->unit = sv.unit;
    C->file = sv.file;
}

typedef struct TN {
    char s[160];
} TN;

static TN tname(const ec_Type *t) {
    TN n;
    ec_ty_name(t, n.s, sizeof n.s);
    return n;
}

/* ---- allocation and types ------------------------------------------------------ */

static void *alloc(Checker *C, size_t n) {
    return ec_arena_alloc(C->arena, n);
}

static ec_Type *ty(Checker *C, ec_TypeKind k) {
    return &C->ty[k];
}

static ec_Type *err_ty(Checker *C) {
    return &C->ty[TY_ERROR];
}

static int is_err(const ec_Type *t) {
    return !t || t->kind == TY_ERROR;
}

static int init_builtin_types(Checker *C) {
    static const struct {
        ec_TypeKind k;
        const char *name;
    } names[] = {
        {TY_ERROR, "<error>"}, {TY_VOID, "void"},  {TY_BOOL, "bool"},     {TY_I8, "int8"},
        {TY_I16, "int16"},     {TY_I32, "int"},    {TY_I64, "long"},      {TY_U8, "byte"},
        {TY_U16, "uint16"},    {TY_U32, "uint"},   {TY_U64, "ulong"},     {TY_F32, "float"},
        {TY_F64, "double"},    {TY_CHAR, "char"},  {TY_STRING, "string"},
        {TY_UNTYPED_INT, "integer constant"},     {TY_UNTYPED_FLOAT, "floating-point constant"},
        {TY_NULL, "NULL"},     {TY_SBUF, "<buffer>"}, {TY_BYTES, "Bytes"},
    };
    size_t i;
    C->ty = (ec_Type *)alloc(C, TY__BUILTIN_COUNT * sizeof *C->ty);
    if (!C->ty) return 0;
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        ec_Type *t = &C->ty[names[i].k];
        t->kind = names[i].k;
        t->name = names[i].name;
        t->slots = names[i].k == TY_VOID ? 0 : 1;
        t->plain = names[i].k != TY_STRING && names[i].k != TY_NULL && names[i].k != TY_SBUF &&
                   names[i].k != TY_BYTES;
        t->state = 2;
    }
    return 1;
}

static ec_Type *builtin_for_tok(Checker *C, ec_TokKind k) {
    switch (k) {
    case TK_KW_VOID: return ty(C, TY_VOID);
    case TK_KW_BOOL: return ty(C, TY_BOOL);
    case TK_KW_STRING: return ty(C, TY_STRING);
    case TK_KW_CHAR_T: return ty(C, TY_CHAR);
    case TK_KW_INT8: return ty(C, TY_I8);
    case TK_KW_INT16: return ty(C, TY_I16);
    case TK_KW_INT32: case TK_KW_INT: return ty(C, TY_I32);
    case TK_KW_INT64: case TK_KW_LONG: return ty(C, TY_I64);
    case TK_KW_UINT8: case TK_KW_BYTE: return ty(C, TY_U8);
    case TK_KW_UINT16: return ty(C, TY_U16);
    case TK_KW_UINT32: case TK_KW_UINT: return ty(C, TY_U32);
    case TK_KW_UINT64: case TK_KW_ULONG: return ty(C, TY_U64);
    case TK_KW_FLOAT: return ty(C, TY_F32);
    case TK_KW_DOUBLE: return ty(C, TY_F64);
    default: return NULL;
    }
}

/* string and Bytes share their representation and their read operations. */
static int is_strlike(const ec_Type *t) {
    return t->kind == TY_STRING || t->kind == TY_BYTES;
}

static int is_scalar(const ec_Type *t) {
    return t->kind >= TY_BOOL && t->kind <= TY_STRING ? 1 : t->kind == TY_ENUM;
}

/* ---- symbols and scopes -------------------------------------------------------- */

static ec_Sym *new_sym(Checker *C, ec_SymKind k, const char *name, ec_Span sp) {
    ec_Sym *s = (ec_Sym *)alloc(C, sizeof *s);
    if (!s) return NULL;
    s->kind = k;
    s->name = name;
    s->span = sp;
    s->slot = -1;
    s->index = -1;
    s->unit = -1;
    return s;
}

static const struct {
    const char *name;
    ec_Builtin  b;
} builtin_funcs[] = {
    {"print", BI_PRINT},
    {"to_string", BI_TO_STRING},
    {"assert", BI_ASSERT},
    {"array_push", BI_ARRAY_PUSH},
    {"array_pop", BI_ARRAY_POP},
    {"array_insert", BI_ARRAY_INSERT},
    {"array_remove", BI_ARRAY_REMOVE},
    {"array_clear", BI_ARRAY_CLEAR},
    {"wrapping_add", BI_WRAPPING_ADD},
    {"wrapping_sub", BI_WRAPPING_SUB},
    {"wrapping_mul", BI_WRAPPING_MUL},
    {"format", BI_FORMAT},
    {"copy", BI_COPY},
    {"abs", BI_ABS},
    {"min", BI_MIN},
    {"max", BI_MAX},
    {"clamp", BI_CLAMP},
    {"sb_appendf", BI_SB_APPENDF},
    {"to_bytes", BI_TO_BYTES},
    {"from_bytes", BI_FROM_BYTES},
    {"map_has", BI_MAP_HAS},
    {"map_get", BI_MAP_GET},
    {"map_remove", BI_MAP_REMOVE},
    {"map_clear", BI_MAP_CLEAR},
    {"__repl_show", BI_REPL_SHOW},
    {"__repl_typeof", BI_REPL_TYPEOF},
};

static const char *intern_cstr(Checker *C, const char *s) {
    return ec_intern(C->in, s, strlen(s));
}

static ec_Sym *put_builtin(Checker *C, ec_SymKind k, const char *cname) {
    const char *name = intern_cstr(C, cname);
    ec_Span none;
    ec_Sym *s;
    memset(&none, 0, sizeof none);
    if (!name) return NULL;
    s = new_sym(C, k, name, none);
    if (!s) return NULL;
    if (ec_ptrmap_put(&C->builtins, name, s) != 0) C->arena->oom = 1;
    return s;
}

static ec_Type *make_type(Checker *C, ec_TypeKind k);

/* A built-in struct type with the given (name, type) members. */
static ec_Type *builtin_struct(Checker *C, const char *name, const char *const *fnames,
                               ec_Type *const *ftypes, size_t n) {
    ec_Type *t = make_type(C, TY_STRUCT);
    ec_Sym *s;
    size_t i;
    if (!t) return NULL;
    t->name = intern_cstr(C, name);
    t->nfields = n;
    t->fields = (ec_Field *)alloc(C, n * sizeof *t->fields);
    if (!t->fields || !t->name) return NULL;
    t->plain = 1;
    for (i = 0; i < n; i++) {
        /* Names that are not identifiers (e.g. "(buffer)") cannot be used
         * from scripts: member lookup compares interned pointers. */
        t->fields[i].name = intern_cstr(C, fnames[i]);
        t->fields[i].type = ftypes[i];
        t->fields[i].offset = t->slots;
        t->slots += ftypes[i]->slots;
        if (!ftypes[i]->plain) t->plain = 0;
    }
    s = put_builtin(C, SYM_TYPE, name);
    if (s) s->type = t;
    return t;
}

int ec_check_is_builtin(const char *name) {
    static const char *const others[] = {"error", "StringBuilder", "BytesBuilder", "Bytes", "Arena",
                                         "M_PI", "M_E"};
    size_t i;
    for (i = 0; i < sizeof builtin_funcs / sizeof builtin_funcs[0]; i++)
        if (strcmp(builtin_funcs[i].name, name) == 0) return 1;
    for (i = 0; i < ec_nnatives; i++)
        if (strcmp(ec_natives[i].name, name) == 0) return 1;
    for (i = 0; i < sizeof others / sizeof others[0]; i++)
        if (strcmp(others[i], name) == 0) return 1;
    return 0;
}

static void declare_builtins(Checker *C) {
    size_t i;
    for (i = 0; i < sizeof builtin_funcs / sizeof builtin_funcs[0]; i++) {
        ec_Sym *s = put_builtin(C, SYM_BUILTIN, builtin_funcs[i].name);
        if (!s) return;
        s->builtin = builtin_funcs[i].b;
    }
    for (i = 0; i < ec_nnatives; i++) {
        ec_Sym *s = put_builtin(C, SYM_BUILTIN, ec_natives[i].name);
        if (!s) return;
        s->builtin = BI_NATIVE;
        s->native = (int)i;
    }
    {
        static const char *const en[] = {"message", "code", "trace"};
        ec_Type *et[3];
        static const char *const sn[] = {"(buffer)"};
        ec_Type *st[1];
        et[0] = ty(C, TY_STRING);
        et[1] = ty(C, TY_I32);
        et[2] = ty(C, TY_STRING);
        st[0] = ty(C, TY_SBUF);
        C->error_ty = builtin_struct(C, "error", en, et, 3);
        C->sb_ty = builtin_struct(C, "StringBuilder", sn, st, 1);
        C->bb_ty = builtin_struct(C, "BytesBuilder", sn, st, 1);
        {
            ec_Sym *bs = put_builtin(C, SYM_TYPE, "Bytes");
            if (bs) bs->type = ty(C, TY_BYTES);
            else C->arena->oom = 1;
        }
        C->arena_ty = make_type(C, TY_STRUCT);
        if (C->arena_ty) {
            ec_Sym *as = put_builtin(C, SYM_TYPE, "Arena");
            C->arena_ty->name = intern_cstr(C, "Arena");
            C->arena_ty->opaque = 1;
            C->arena_ty->state = 2;
            if (as) as->type = C->arena_ty;
            if (!as || !C->arena_ty->name) C->arena_ty = NULL;
        }
        if (!C->error_ty || !C->sb_ty || !C->bb_ty || !C->arena_ty) C->arena->oom = 1;
    }
    {
        static const struct {
            const char *name;
            double      v;
        } consts[] = {{"M_PI", 3.14159265358979323846}, {"M_E", 2.71828182845904523536}};
        for (i = 0; i < sizeof consts / sizeof consts[0]; i++) {
            ec_Sym *s = put_builtin(C, SYM_VAR, consts[i].name);
            if (!s) return;
            s->type = ty(C, TY_F64);
            s->is_global = 1;
            s->is_const = 1;
            s->state = 2;
            s->cv.kind = CV_FLOAT;
            s->cv.f = consts[i].v;
        }
    }
}

static void push_scope(Checker *C) {
    EC_VEC_PUSH(C->A, &C->scopes, C->locals.count, &C->vec_err);
}

static void pop_scope(Checker *C) {
    if (C->scopes.count) C->locals.count = C->scopes.items[--C->scopes.count];
}

static ec_Sym *lookup_local(Checker *C, const char *name) {
    size_t i = C->locals.count;
    while (i-- > 0) {
        if (C->locals.items[i].name == name) return C->locals.items[i].sym;
    }
    return NULL;
}

/* A top-level name visible in the current file (not built-ins). */
static ec_Sym *lookup_global(Checker *C, const char *name) {
    ec_Sym *s = C->unit ? (ec_Sym *)ec_ptrmap_get(&C->unit->own, name) : NULL;
    if (!s) s = (ec_Sym *)ec_ptrmap_get(&C->host, name);
    if (!s && C->unit) s = (ec_Sym *)ec_ptrmap_get(&C->unit->imported, name);
    return s;
}

static ec_Sym *lookup(Checker *C, const char *name) {
    ec_Sym *s = lookup_local(C, name);
    if (!s) s = lookup_global(C, name);
    return s ? s : (ec_Sym *)ec_ptrmap_get(&C->builtins, name);
}

static const char *unit_file(const Checker *C, const ec_Sym *s) {
    return s->unit >= 0 && (size_t)s->unit < C->nunits ? C->units[s->unit].ast->file : "?";
}

/* Using a name that two imported files export. */
static void report_ambiguous(Checker *C, ec_Span sp, const ec_Sym *s) {
    error_at(C, sp,
             "'%s' is ambiguous: it is exported by both '%s' and '%s' (declare it in this file "
             "to choose, or rename one)",
             s->name, unit_file(C, s->ambig_a), unit_file(C, s->ambig_b));
}

static void declare_local(Checker *C, ec_Sym *s) {
    size_t start = C->scopes.count ? C->scopes.items[C->scopes.count - 1] : 0, i;
    LocalEntry e;
    for (i = start; i < C->locals.count; i++) {
        if (C->locals.items[i].name == s->name) {
            error_at(C, s->span, "redefinition of '%s'", s->name);
            note_at(C, C->locals.items[i].sym->span, "'%s' was previously declared here",
                    s->name);
            return;
        }
    }
    e.name = s->name;
    e.sym = s;
    EC_VEC_PUSH(C->A, &C->locals, e, &C->vec_err);
}

/* Edit distance for "did you mean" suggestions. */
static size_t edit_distance(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b), i, j;
    size_t row[64];
    if (la >= 63 || lb >= 63) return 99;
    for (j = 0; j <= lb; j++) row[j] = j;
    for (i = 1; i <= la; i++) {
        size_t prev = row[0];
        row[0] = i;
        for (j = 1; j <= lb; j++) {
            size_t cur = row[j];
            size_t best = prev + (a[i - 1] == b[j - 1] ? 0 : 1);
            if (row[j] + 1 < best) best = row[j] + 1;
            if (row[j - 1] + 1 < best) best = row[j - 1] + 1;
            row[j] = best;
            prev = cur;
        }
    }
    return row[lb];
}

static void consider(const char *name, const char *cand, const char **best, size_t *best_d) {
    if (strncmp(cand, "__repl_", 7) == 0) return; /* internal to REPL layers */
    size_t d, limit;
    if (!cand || cand == name) return;
    d = edit_distance(name, cand);
    limit = strlen(name) / 3 + 1;
    if (limit > 3) limit = 3;
    if (d <= limit && d < *best_d) {
        *best = cand;
        *best_d = d;
    }
}

static const char *suggest_name(Checker *C, const char *name, int want_types) {
    const char *best = NULL;
    size_t best_d = 99, i;
    if (!want_types) {
        for (i = 0; i < C->locals.count; i++)
            consider(name, C->locals.items[i].name, &best, &best_d);
    }
    {
        const ec_PtrMap *maps[3];
        size_t m;
        maps[0] = &C->host;
        maps[1] = C->unit ? &C->unit->own : NULL;
        maps[2] = C->unit ? &C->unit->imported : NULL;
        for (m = 0; m < 3; m++) {
            if (!maps[m]) continue;
            for (i = 0; i < maps[m]->cap; i++) {
                const ec_Sym *s = (const ec_Sym *)maps[m]->vals[i];
                if (!maps[m]->keys[i]) continue;
                if (want_types != (s->kind == SYM_TYPE)) continue;
                consider(name, s->name, &best, &best_d);
            }
        }
    }
    for (i = 0; i < C->builtins.cap; i++) {
        const ec_Sym *s = (const ec_Sym *)C->builtins.vals[i];
        if (!C->builtins.keys[i]) continue;
        if (want_types != (s->kind == SYM_TYPE)) continue;
        consider(name, s->name, &best, &best_d);
    }
    return best;
}

static const char *suggest_field(const ec_Type *t, const char *name) {
    const char *best = NULL;
    size_t best_d = 99, i;
    for (i = 0; i < t->nfields; i++) consider(name, t->fields[i].name, &best, &best_d);
    return best;
}

/* ---- constants ------------------------------------------------------------------- */

static void set_int_const(ec_Expr *e, uint64_t bits) {
    memset(&e->cv, 0, sizeof e->cv);
    e->cv.kind = CV_INT;
    e->cv.bits = bits;
}

/* Normalize raw bits to the canonical representation of integer type t
 * (sign- or zero-extended from its width). */
static uint64_t normalize_bits(uint64_t bits, const ec_Type *t) {
    unsigned b = ec_ty_int_bits(t);
    if (b == 0 || b == 64) return bits;
    if (ec_ty_is_signed(t)) {
        uint64_t m = (uint64_t)1 << (b - 1);
        bits &= ((uint64_t)1 << b) - 1;
        return (bits ^ m) - m;
    }
    return bits & (((uint64_t)1 << b) - 1);
}

/* Describe a constant integer for messages. */
static void const_int_str(const ec_Const *cv, int is_signed, char *buf, size_t n) {
    if (is_signed && !cv->big) snprintf(buf, n, "%lld", (long long)(int64_t)cv->bits);
    else snprintf(buf, n, "%llu", (unsigned long long)cv->bits);
}

static int const_is_signed(const ec_Expr *e) {
    return e->type->kind == TY_UNTYPED_INT ? !e->cv.big : ec_ty_is_signed(e->type);
}

/* Convert constant `e` (already type-checked) to type `to` in place.
 * Returns 0 if the value does not fit (caller reports). */
static int const_convert(Checker *C, ec_Expr *e, ec_Type *to) {
    ec_Type *from = e->type;
    ec_Const *cv = &e->cv;
    (void)C;
    if (cv->kind == CV_NONE) return 1;

    if (cv->kind == CV_INT || cv->kind == CV_CHAR || cv->kind == CV_BOOL) {
        int sgn = (cv->kind == CV_INT) ? const_is_signed(e) : 0;
        if (ec_ty_is_int(to) || to->kind == TY_ENUM) {
            const ec_Type *range = to->kind == TY_ENUM ? &C->ty[TY_I32] : to;
            if (!ec_int_fits(cv->bits, sgn, range)) return 0;
            cv->kind = CV_INT;
            cv->bits = normalize_bits(cv->bits, range);
            cv->big = 0;
            return 1;
        }
        if (to->kind == TY_CHAR) {
            if ((sgn && (int64_t)cv->bits < 0) || cv->bits > 0x10FFFF ||
                (cv->bits >= 0xD800 && cv->bits <= 0xDFFF))
                return 0;
            cv->kind = CV_CHAR;
            return 1;
        }
        if (ec_ty_is_float(to) || to->kind == TY_UNTYPED_FLOAT) {
            double d = sgn ? (double)(int64_t)cv->bits : (double)cv->bits;
            if (to->kind == TY_F32) d = (double)(float)d;
            cv->kind = CV_FLOAT;
            cv->f = d;
            return 1;
        }
        if (to->kind == TY_BOOL) {
            cv->kind = CV_BOOL;
            return 1;
        }
        return 1;
    }
    if (cv->kind == CV_FLOAT) {
        if (ec_ty_is_int(to)) {
            double d = cv->f, t = d < 0 ? ceil(d) : floor(d);
            if (d != d) return 0;
            if (ec_ty_is_signed(to)) {
                if (t < -9223372036854775808.0 || t >= 9223372036854775808.0) return 0;
                if (!ec_int_fits((uint64_t)(int64_t)t, 1, to)) return 0;
                cv->bits = normalize_bits((uint64_t)(int64_t)t, to);
            } else {
                if (t < 0 || t >= 18446744073709551616.0) return 0;
                if (!ec_int_fits((uint64_t)t, 0, to)) return 0;
                cv->bits = (uint64_t)t;
            }
            cv->kind = CV_INT;
            return 1;
        }
        if (to->kind == TY_F32) {
            float f = (float)cv->f;
            if (isinf(f) && !isinf(cv->f)) return 0;
            cv->f = (double)f;
        }
        return 1;
    }
    (void)from;
    return 1;
}

/* ---- conversions -------------------------------------------------------------------- */

/* Implicit conversions that cannot lose information (spec 3.4). */
static int implicit_ok(const ec_Type *from, const ec_Type *to) {
    if (ec_ty_equal(from, to)) return 1;
    if (ec_ty_is_int(from) && ec_ty_is_int(to)) {
        unsigned fb = ec_ty_int_bits(from), tb = ec_ty_int_bits(to);
        if (ec_ty_is_signed(from) == ec_ty_is_signed(to)) return fb < tb;
        return ec_ty_is_unsigned(from) && fb < tb; /* unsigned -> wider signed */
    }
    if (ec_ty_is_int(from) && to->kind == TY_F64) return ec_ty_int_bits(from) <= 32;
    if (from->kind == TY_F32 && to->kind == TY_F64) return 1;
    /* T * -> const T *, T[] -> const T[] */
    if ((from->kind == TY_PTR && to->kind == TY_PTR) ||
        (from->kind == TY_SLICE && to->kind == TY_SLICE))
        return ec_ty_equal(from->elem, to->elem) && (!from->cnst || to->cnst);
    /* arrays view as slices (spec 3.6) */
    if ((from->kind == TY_ARRAY || from->kind == TY_DYNARRAY) && to->kind == TY_SLICE)
        return ec_ty_equal(from->elem, to->elem);
    if (from->kind == TY_NULL) return to->kind == TY_PTR || to->kind == TY_FUNC;
    return 0;
}

static int explicit_ok(const ec_Type *from, const ec_Type *to) {
    if (ec_ty_equal(from, to)) return 1;
    if (ec_ty_is_numeric(from) && ec_ty_is_numeric(to)) return 1;
    if ((from->kind == TY_CHAR && ec_ty_is_int(to)) || (ec_ty_is_int(from) && to->kind == TY_CHAR))
        return 1;
    if ((from->kind == TY_ENUM && ec_ty_is_int(to)) || (ec_ty_is_int(from) && to->kind == TY_ENUM))
        return 1;
    if (from->kind == TY_BOOL && ec_ty_is_int(to)) return 1;
    return implicit_ok(from, to);
}

static ec_Expr *wrap_conv(Checker *C, ec_Expr *e, ec_Type *to) {
    ec_Expr *c = (ec_Expr *)alloc(C, sizeof *c);
    if (!c) return e;
    c->kind = E_CONV;
    c->span = e->span;
    c->type = to;
    c->u.conv.x = e;
    if (e->cv.kind != CV_NONE) {
        c->cv = e->cv;
        c->type = e->type; /* const_convert reads the source type */
        if (!const_convert(C, c, to)) c->cv.kind = CV_NONE;
        c->type = to;
    }
    return c;
}

static void conversion_hint(const ec_Type *from, const ec_Type *to, char *buf, size_t n) {
    buf[0] = '\0';
    if (to->kind == TY_STRING && (ec_ty_is_numeric(from) || from->kind == TY_BOOL ||
                                  from->kind == TY_CHAR || ec_ty_is_untyped(from))) {
        snprintf(buf, n, " (use to_string() to format a value as text)");
    } else if (ec_ty_is_int(from) && ec_ty_is_int(to) &&
               ec_ty_is_signed(from) != ec_ty_is_signed(to)) {
        snprintf(buf, n, " (mixing signed and unsigned integers needs an explicit cast)");
    } else if (to->kind == TY_BOOL && (ec_ty_is_numeric(from) || ec_ty_is_untyped(from))) {
        snprintf(buf, n, " (conditions must be bool; compare explicitly, e.g. x != 0)");
    } else if (to->kind == TY_BOOL && (from->kind == TY_PTR || from->kind == TY_FUNC)) {
        snprintf(buf, n, " (conditions must be bool; compare explicitly, e.g. p != NULL)");
    } else if (from->kind == TY_PTR && to->kind == TY_PTR && from->cnst && !to->cnst &&
               ec_ty_equal(from->elem, to->elem)) {
        snprintf(buf, n, " (the pointer is to const data)");
    } else if (from->kind == TY_SLICE && to->kind == TY_SLICE && from->cnst && !to->cnst &&
               ec_ty_equal(from->elem, to->elem)) {
        snprintf(buf, n, " (the slice is of const elements)");
    } else if (from->kind == TY_NULL) {
        snprintf(buf, n, " (NULL can only be used with pointers)");
    } else if (from->kind == TY_STRUCT && to->kind == TY_PTR && ec_ty_equal(from, to->elem)) {
        snprintf(buf, n, " (take its address with '&')");
    } else if (from->kind == TY_PTR && ec_ty_equal(from->elem, to)) {
        snprintf(buf, n, " (dereference it with '*')");
    } else if (explicit_ok(from, to) || (ec_ty_is_untyped(from) && ec_ty_is_numeric(to))) {
        TN t = tname(to);
        /* The type name is cut short rather than the hint's closing part. */
        int room = n > 33 ? (int)(n - 33) : 0;
        snprintf(buf, n, " (use an explicit cast: (%.*s)value)", room, t.s);
    }
}

/* ---- lvalues and addresses ------------------------------------------------------------ */

/* Is `e` a storage location (something `&` can apply to)? On success
 * *ro says whether it is read-only (a const variable, or reached through a
 * const pointer or slice). */
static int lvalue_info(const ec_Expr *e, int *ro) {
    switch (e->kind) {
    case E_IDENT: {
        const ec_Sym *s = e->u.ident.sym;
        if (!s || s->kind != SYM_VAR) return 0;
        *ro = s->is_const;
        return 1;
    }
    case E_MEMBER:
        if (e->u.member.field < 0) return 0;
        if (e->u.member.arrow) {
            *ro = e->u.member.x->type->cnst;
            return 1;
        }
        return lvalue_info(e->u.member.x, ro);
    case E_INDEX: {
        const ec_Type *xt = e->u.index.x->type;
        if (xt->kind == TY_DYNARRAY || xt->kind == TY_MAP) {
            *ro = 0;
            return 1;
        }
        if (xt->kind == TY_SLICE) {
            *ro = xt->cnst;
            return 1;
        }
        if (xt->kind == TY_ARRAY) return lvalue_info(e->u.index.x, ro);
        return 0;
    }
    case E_UNARY:
        if (e->u.unary.op != TK_STAR) return 0;
        *ro = e->u.unary.x->type->cnst;
        return 1;
    default:
        return 0;
    }
}

/* The variable whose storage `e` designates, if it is a variable's own
 * storage (not memory reached through a pointer, slice or dynamic array). */
static ec_Sym *lvalue_root(const ec_Expr *e) {
    switch (e->kind) {
    case E_IDENT: return e->u.ident.sym;
    case E_MEMBER: return e->u.member.arrow ? NULL : lvalue_root(e->u.member.x);
    case E_INDEX:
        return e->u.index.x->type->kind == TY_ARRAY ? lvalue_root(e->u.index.x) : NULL;
    default: return NULL;
    }
}

/* Is `e` storage inside a map's entry (`m[k]`, `m[k].f`, `m[k].arr[i]`)?
 * Entries move when the map changes, so their addresses cannot be taken
 * (docs/DEFERRED_FEATURES.md). */
static int in_map_entry(const ec_Expr *e) {
    switch (e->kind) {
    case E_MEMBER: return !e->u.member.arrow && in_map_entry(e->u.member.x);
    case E_INDEX: {
        const ec_Type *xt = e->u.index.x->type;
        if (xt->kind == TY_MAP) return 1;
        return xt->kind == TY_ARRAY && in_map_entry(e->u.index.x);
    }
    default: return 0;
    }
}

static void map_entry_error(Checker *C, ec_Span sp, const char *what) {
    error_at(C, sp, "cannot %s inside a map entry (entries move when the map changes); "
                    "copy it to a variable, or store pointers in the map",
             what);
}

/* Taking the address of a local moves it to the heap (spec 3.5). */
static void mark_addr_taken(const ec_Expr *e) {
    ec_Sym *s = lvalue_root(e);
    if (s && s->kind == SYM_VAR && !s->is_global) s->boxed = 1;
}

/* A fixed-size array used as a slice: an lvalue is viewed in place, any
 * other array value is copied to the heap first. */
static int array_view(Checker *C, ec_Expr *e, int want_const) {
    int ro = 0;
    if (in_map_entry(e)) {
        map_entry_error(C, e->span, "use an array as a slice");
        return 0;
    }
    if (lvalue_info(e, &ro)) {
        if (ro && !want_const) {
            error_at(C, e->span, "cannot use a const array as a slice of non-const elements "
                                 "(declare the slice const T name[])");
            return 0;
        }
        mark_addr_taken(e);
    }
    return 1;
}

/* Convert *ep to `to`, reporting an error mentioning `ctx` on failure.
 * Returns 1 on success. */
static int coerce(Checker *C, ec_Expr **ep, ec_Type *to, const char *ctx) {
    ec_Expr *e = *ep;
    ec_Type *from;
    char hint[128];
    if (!e) return 0;
    from = e->type;
    if (is_err(from) || is_err(to)) return 0;
    if (ec_ty_equal(from, to)) return 1;

    if (from->kind == TY_UNTYPED_INT) {
        char v[32];
        if (ec_ty_is_int(to) || ec_ty_is_float(to)) {
            if (const_convert(C, e, to)) {
                e->type = to;
                return 1;
            }
            const_int_str(&e->cv, !e->cv.big, v, sizeof v);
            {
                TN t = tname(to);
                error_at(C, e->span, "integer constant %s does not fit in '%s'", v, t.s);
            }
            return 0;
        }
    } else if (from->kind == TY_UNTYPED_FLOAT) {
        if (ec_ty_is_float(to)) {
            if (const_convert(C, e, to)) {
                e->type = to;
                return 1;
            }
            {
                TN t = tname(to);
                error_at(C, e->span, "floating-point constant is out of range for '%s'", t.s);
            }
            return 0;
        }
        if (ec_ty_is_int(to)) {
            TN t = tname(to);
            error_at(C, e->span,
                     "cannot implicitly convert a floating-point constant to '%s' %s (use an "
                     "explicit cast, which truncates)",
                     t.s, ctx);
            return 0;
        }
    } else if (implicit_ok(from, to)) {
        if (from->kind == TY_ARRAY && to->kind == TY_SLICE && !array_view(C, e, to->cnst))
            return 0;
        *ep = wrap_conv(C, e, to);
        return 1;
    }
    conversion_hint(from, to, hint, sizeof hint);
    {
        TN f = tname(from), t = tname(to);
        /* untyped constants read better unquoted: "cannot convert integer constant to ..." */
        error_at(C, e->span, ec_ty_is_untyped(from) ? "cannot convert %s to '%s' %s%s"
                                                    : "cannot convert '%s' to '%s' %s%s",
                 f.s, t.s, ctx, hint);
    }
    return 0;
}

/* Give an untyped constant its default type (int, long, ulong or double). */
static void default_type(Checker *C, ec_Expr **ep) {
    ec_Expr *e = *ep;
    if (!e || !e->type) return;
    if (e->type->kind == TY_UNTYPED_INT) {
        ec_Type *t = ty(C, TY_I32);
        if (e->cv.big) t = ty(C, TY_U64);
        else if (!ec_int_fits(e->cv.bits, 1, t)) t = ty(C, TY_I64);
        coerce(C, ep, t, "");
    } else if (e->type->kind == TY_UNTYPED_FLOAT) {
        coerce(C, ep, ty(C, TY_F64), "");
    }
}

/* ---- type expressions --------------------------------------------------------------- */

static ec_Type *check_expr(Checker *C, ec_Expr **ep);
static int check_expr_to(Checker *C, ec_Expr **ep, ec_Type *to, const char *ctx);
static void resolve_struct(Checker *C, ec_Type *t);
static void resolve_enum(Checker *C, ec_Type *t);
static ec_Type *resolve_typedef(Checker *C, ec_Sym *s);

/* Make sure a type's size is known (structs embedded by value). */
static void ensure_layout(Checker *C, ec_Type *t) {
    if (t->kind == TY_STRUCT) resolve_struct(C, t);
    else if (t->kind == TY_ARRAY) ensure_layout(C, t->elem);
}

/* Evaluate a constant integer expression (array sizes, enum values). */
static int const_int_expr(Checker *C, ec_Expr **ep, const char *what, int64_t *out) {
    ec_Type *t = check_expr(C, ep);
    ec_Expr *e = *ep;
    if (is_err(t)) return 0;
    if (!(t->kind == TY_UNTYPED_INT || ec_ty_is_int(t)) || e->cv.kind != CV_INT) {
        error_at(C, e->span, "%s must be a constant integer expression", what);
        return 0;
    }
    if (e->cv.big || (ec_ty_is_unsigned(t) && e->cv.bits > (uint64_t)INT64_MAX)) {
        error_at(C, e->span, "%s is too large", what);
        return 0;
    }
    *out = (int64_t)e->cv.bits;
    return 1;
}

static ec_Type *make_type(Checker *C, ec_TypeKind k) {
    ec_Type *t = (ec_Type *)alloc(C, sizeof *t);
    if (!t) return NULL;
    t->kind = k;
    t->state = 2;
    return t;
}

static ec_Type *lookup_type_name(Checker *C, const char *name, ec_Span sp) {
    ec_Sym *s = lookup_global(C, name);
    if (!s) s = (ec_Sym *)ec_ptrmap_get(&C->builtins, name);
    if (s && s->ambig_a) {
        report_ambiguous(C, sp, s);
        return err_ty(C);
    }
    if (!s || s->kind != SYM_TYPE) {
        const char *sug = suggest_name(C, name, 1);
        if (sug) error_at(C, sp, "unknown type '%s'; did you mean '%s'?", name, sug);
        else error_at(C, sp, "unknown type '%s'", name);
        return err_ty(C);
    }
    if (!s->type) return resolve_typedef(C, s);
    return s->type;
}

static ec_Type *ptr_to(Checker *C, ec_Type *elem, int cnst) {
    ec_Type *t = make_type(C, TY_PTR);
    if (!t) return err_ty(C);
    t->elem = elem;
    t->cnst = cnst;
    t->slots = 2;
    return t;
}

static ec_Type *slice_of(Checker *C, ec_Type *elem, int cnst) {
    ec_Type *t = make_type(C, TY_SLICE);
    if (!t) return err_ty(C);
    t->elem = elem;
    t->cnst = cnst;
    t->slots = 3;
    return t;
}

/* Is a variable declared with this type read-only? `const int x` and
 * `int *const p` are; `const int *p` and `const int s[]` are not (their
 * elements are). */
static int te_var_const(const ec_TypeExpr *te) {
    if (te->ptr_depth) return te->ptr_const;
    if (te->array == ARR_SLICE) return 0;
    return te->is_const;
}

static int is_array_like(const ec_Type *t) {
    return t->kind == TY_ARRAY || t->kind == TY_DYNARRAY || t->kind == TY_SLICE;
}

/* Map keys: the types whose == compares values and never fails
 * (docs/DEFERRED_FEATURES.md). */
static int map_key_ok(const ec_Type *t) {
    return ec_ty_is_int(t) || t->kind == TY_CHAR || t->kind == TY_BOOL ||
           t->kind == TY_ENUM || t->kind == TY_STRING || t->kind == TY_BYTES;
}

static const char *map_key_hint(const ec_Type *t) {
    if (ec_ty_is_float(t)) return "NaN is not equal to itself, and 0.0 == -0.0";
    if (t->kind == TY_PTR) return "a map keyed by pointers would keep every key alive; key it by an id instead";
    return "";
}

/* Resolve a written type. `auto` returns NULL (callers handle inference). */
static ec_Type *resolve_te(Checker *C, ec_TypeExpr *te) {
    ec_Type *base, *t;
    int i;
    if (!te) return err_ty(C);
    if (te->resolved) return te->resolved;
    if (te->base == TK_KW_AUTO) {
        if (te->array != ARR_NONE || te->ptr_depth) {
            error_at(C, te->span, "'auto' cannot be combined with array or pointer declarators");
            return te->resolved = err_ty(C);
        }
        return NULL;
    }
    base = te->base == TK_IDENT ? lookup_type_name(C, te->name, te->span)
                                : builtin_for_tok(C, te->base);
    if (!base) base = err_ty(C);
    t = base;
    if (base->opaque && !te->ptr_depth) {
        error_at(C, te->span, "'%s' is a handle type%s; it can only be used through a pointer "
                              "('%s *')",
                 base->name, base->decl ? " of the host application" : "", base->name);
        return te->resolved = err_ty(C);
    }
    if (te->ptr_depth && !is_err(base)) {
        if (base->kind == TY_VOID) {
            error_at(C, te->span, "'void *' is not supported (EasyC has no untyped pointers); "
                                  "use a pointer to a specific type");
            return te->resolved = err_ty(C);
        }
        if (is_array_like(base)) {
            error_at(C, te->ptr_span, "pointers to arrays are not supported; use a slice "
                                      "(T name[]) or put the array in a struct");
            return te->resolved = err_ty(C);
        }
        if (base->kind == TY_MAP) {
            error_at(C, te->ptr_span, "pointers to maps are not supported; a map is shared "
                                      "when it is assigned or passed");
            return te->resolved = err_ty(C);
        }
        for (i = 0; i < te->ptr_depth; i++) t = ptr_to(C, t, i == 0 ? te->is_const : 0);
    }
    if (te->is_funcptr) {
        ec_Type *ft = make_type(C, TY_FUNC);
        size_t k;
        if (!ft) return err_ty(C);
        ft->ret = t;
        ft->slots = 1;
        ft->nfparams = te->nfparams;
        ft->fparams = (ec_Type **)alloc(C, (te->nfparams + 1) * sizeof *ft->fparams);
        if (!ft->fparams) return err_ty(C);
        for (k = 0; k < te->nfparams; k++) {
            ec_Type *pt = resolve_te(C, te->fparams[k]);
            if (!pt) {
                error_at(C, te->fparams[k]->span, "parameter types cannot be 'auto'");
                pt = err_ty(C);
            } else if (pt->kind == TY_VOID) {
                error_at(C, te->fparams[k]->span, "parameters cannot have type 'void'");
                pt = err_ty(C);
            }
            ft->fparams[k] = pt;
        }
        te->resolved = ft;
        return ft;
    }
    if (te->array != ARR_NONE && !is_err(t)) {
        if (t->kind == TY_VOID) {
            error_at(C, te->span, "arrays of 'void' are not allowed");
            return te->resolved = err_ty(C);
        }
        if (is_array_like(t) || t->kind == TY_MAP) {
            if (te->array == ARR_MAP)
                error_at(C, te->array_span, "a map's values cannot be arrays or maps; wrap them "
                                            "in a struct");
            else
                error_at(C, te->array_span, "arrays of %s are not supported; use an array of "
                                            "structs",
                         t->kind == TY_MAP ? "maps" : "arrays");
            return te->resolved = err_ty(C);
        }
        switch (te->array) {
        case ARR_FIXED: {
            int64_t n;
            ec_Type *elem = t;
            if (!const_int_expr(C, &te->array_len, "array size", &n)) return te->resolved = err_ty(C);
            if (n <= 0) {
                error_at(C, te->array_len->span, "array size must be positive (got %lld)",
                         (long long)n);
                return te->resolved = err_ty(C);
            }
            ensure_layout(C, elem);
            if (is_err(elem) || (elem->kind == TY_STRUCT && elem->state != 2))
                return te->resolved = err_ty(C);
            if ((uint64_t)n * elem->slots > EC_MAX_TYPE_SLOTS) {
                error_at(C, te->array_span,
                         "array is too large for a fixed-size array; use a dynamic array "
                         "(T name[..]) instead");
                return te->resolved = err_ty(C);
            }
            t = make_type(C, TY_ARRAY);
            if (!t) return err_ty(C);
            t->elem = elem;
            t->len = (uint32_t)n;
            t->slots = (uint32_t)n * elem->slots;
            t->plain = elem->plain;
            t->has_dyn = elem->has_dyn;
            break;
        }
        case ARR_SLICE:
            t = slice_of(C, t, te->ptr_depth ? 0 : te->is_const);
            break;
        case ARR_DYN: {
            ec_Type *elem = t;
            t = make_type(C, TY_DYNARRAY);
            if (!t) return err_ty(C);
            t->elem = elem;
            t->slots = 1;
            t->plain = 0;
            t->has_dyn = 1;
            break;
        }
        case ARR_MAP: {
            ec_Type *elem = t, *key = resolve_te(C, te->map_key);
            if (!key) {
                error_at(C, te->map_key->span, "a map's key type cannot be 'auto'");
                return te->resolved = err_ty(C);
            }
            if (is_err(key)) return te->resolved = err_ty(C);
            if (!map_key_ok(key)) {
                TN n = tname(key);
                const char *why = map_key_hint(key);
                if (*why)
                    error_at(C, te->map_key->span, "'%s' cannot be a map key: %s", n.s, why);
                else
                    error_at(C, te->map_key->span,
                             "'%s' cannot be a map key (keys may be integers, char, bool, "
                             "enums, string or Bytes)",
                             n.s);
                return te->resolved = err_ty(C);
            }
            t = make_type(C, TY_MAP);
            if (!t) return err_ty(C);
            t->elem = elem;
            t->key = key;
            t->slots = 1;
            t->plain = 0;
            t->has_dyn = 1;
            break;
        }
        default:
            break;
        }
    }
    te->resolved = t;
    return t;
}

static ec_Type *resolve_typedef(Checker *C, ec_Sym *s) {
    const ec_Decl *d = s->decl;
    ec_Type *t;
    Saved sv;
    if (s->type) return s->type;
    if (s->state == 1) {
        error_at(C, s->span, "typedef '%s' refers to itself", s->name);
        return s->type = err_ty(C);
    }
    s->state = 1;
    sv = enter_decl(C, d);
    if (d->u.typedef_.te->base == TK_KW_AUTO) {
        error_at(C, d->u.typedef_.te->span, "'auto' cannot be used in a typedef");
        t = err_ty(C);
    } else {
        t = resolve_te(C, d->u.typedef_.te);
    }
    if (t && t->kind == TY_VOID) {
        error_at(C, d->u.typedef_.te->span, "cannot typedef 'void'");
        t = err_ty(C);
    }
    leave_decl(C, sv);
    s->state = 2;
    s->type = t ? t : err_ty(C);
    return s->type;
}

static void resolve_struct_in(Checker *C, ec_Type *t);

static void resolve_struct(Checker *C, ec_Type *t) {
    Saved sv;
    if (t->state == 2) return;
    sv = enter_decl(C, t->decl);
    resolve_struct_in(C, t);
    leave_decl(C, sv);
}

static void resolve_struct_in(Checker *C, ec_Type *t) {
    const ec_Decl *d = t->decl;
    size_t i, j;
    uint64_t offset = 0;
    int plain = 1, has_dyn = 0, ndelegates = 0, has_defaults = 0;

    if (t->state == 2) return;
    if (t->state == 1) {
        error_at(C, d->name_span,
                 "struct '%s' contains itself by value (use a pointer or a dynamic array)",
                 t->name);
        return;
    }
    t->state = 1;
    t->nfields = d->u.struct_.nfields;
    t->fields = (ec_Field *)alloc(C, (t->nfields ? t->nfields : 1) * sizeof *t->fields);
    if (!t->fields) {
        t->state = 2;
        return;
    }
    for (i = 0; i < t->nfields; i++) {
        const ec_FieldDecl *fd = &d->u.struct_.fields[i];
        ec_Field *f = &t->fields[i];
        ec_Type *ft;
        f->name = fd->name;
        f->span = fd->name_span;
        for (j = 0; j < i; j++) {
            if (t->fields[j].name == f->name) {
                error_at(C, fd->name_span, "duplicate member '%s' in struct '%s'", f->name,
                         t->name);
            }
        }
        if (te_var_const(fd->te)) {
            error_at(C, fd->te->span, "struct members cannot be const");
        }
        ft = resolve_te(C, fd->te);
        if (!ft) {
            error_at(C, fd->te->span, "struct members cannot be declared 'auto'");
            ft = err_ty(C);
        }
        if (ft->kind == TY_VOID) {
            error_at(C, fd->te->span, "struct member '%s' cannot have type 'void'", f->name);
            ft = err_ty(C);
        }
        ensure_layout(C, ft);
        if (ft->kind == TY_STRUCT && ft->state != 2) {
            /* cycle already reported by the inner call */
            if (ft == t) {
                error_at(C, fd->name_span,
                         "struct '%s' contains itself by value (use a pointer: %s *%s)",
                         t->name, t->name, f->name);
            }
            ft = err_ty(C);
        }
        f->type = ft;
        if (fd->delegate) {
            if (!is_err(ft) && (ft->kind != TY_PTR || ft->elem->kind != TY_STRUCT)) {
                TN tn = tname(ft);
                error_at(C, fd->delegate_span,
                         "'[[delegate]]' member '%s' must be a pointer to a struct, not '%s'",
                         f->name, tn.s);
            } else if (ndelegates++) {
                error_at(C, fd->delegate_span,
                         "struct '%s' already has a '[[delegate]]' member; only one is allowed",
                         t->name);
            } else {
                f->delegate = 1;
            }
        }
        f->offset = (uint32_t)offset;
        offset += ft->slots;
        if (offset > EC_MAX_TYPE_SLOTS) {
            error_at(C, d->name_span, "struct '%s' is too large", t->name);
            offset = 0;
        }
        if (!ft->plain) plain = 0;
        if (ft->has_dyn) has_dyn = 1;
        f->fdecl = (ec_FieldDecl *)fd;
        f->dslot = -1;
        if ((fd->init || fd->method) && d->is_host) {
            error_at(C, fd->name_span, "members of host structs cannot have default values");
        } else if (fd->init && ft->has_dyn) {
            /* Every instance would share the one array or map. */
            error_at(C, fd->init->span,
                     "member '%s' cannot have a default value: it holds a dynamic array or "
                     "map, which every instance would share",
                     f->name);
        } else if (fd->init || fd->method) {
            f->has_default = 1;
            has_defaults = 1;
        }
        if (ec_ty_has_defaults(ft)) has_defaults = 1;
    }
    t->slots = (uint32_t)offset;
    t->plain = plain;
    t->has_dyn = has_dyn;
    t->has_defaults = has_defaults;
    t->state = 2;
}

static void resolve_enum(Checker *C, ec_Type *t) {
    const ec_Decl *d = t->decl;
    int64_t next = 0;
    size_t i;
    Saved sv;
    if (t->state == 2) return;
    if (t->state == 1) return; /* member values refer to each other; reported below */
    t->state = 1;
    sv = enter_decl(C, d);
    for (i = 0; i < t->nmembers; i++) {
        ec_Sym *m = t->members[i];
        ec_EnumItem *it = &((ec_Decl *)d)->u.enum_.items[i];
        int64_t v = next;
        if (it->value) {
            if (!const_int_expr(C, &it->value, "enum value", &v)) v = next;
        }
        if (v < INT32_MIN || v > INT32_MAX) {
            error_at(C, it->name_span, "enum value %lld of '%s' does not fit in 'int'",
                     (long long)v, m->name);
            v = 0;
        }
        m->cv.kind = CV_INT;
        m->cv.bits = (uint64_t)v;
        m->state = 2;
        next = v + 1;
    }
    leave_decl(C, sv);
    t->state = 2;
}

/* ---- globals on demand --------------------------------------------------------------- */

static void check_var_init(Checker *C, ec_VarDecl *v, ec_Sym *s);

/* Make sure a global variable has a type (and, for constants, a value). */
static void resolve_global(Checker *C, ec_Sym *s, ec_Span use) {
    ec_VarDecl *v;
    if (s->state == 2) return;
    if (s->state == 1) {
        error_at(C, use, "'%s' is used in its own initializer", s->name);
        s->type = err_ty(C);
        return;
    }
    v = &((ec_Decl *)s->decl)->u.var;
    s->state = 1;
    {
        /* Initializers are checked in the global scope: hide any locals of
         * the function whose body triggered this resolution. */
        size_t saved_locals = C->locals.count, saved_scopes = C->scopes.count;
        size_t saved_targets = C->targets.count;
        ec_Sym *saved_func = C->cur_func;
        ec_Type *saved_ret = C->cur_ret;
        int saved_top = C->top_stmt;
        Saved sv = enter_decl(C, (const ec_Decl *)s->decl);
        C->locals.count = 0;
        C->scopes.count = 0;
        C->targets.count = 0;
        C->cur_func = NULL;
        C->cur_ret = NULL;
        C->top_stmt = 0;
        check_var_init(C, v, s);
        leave_decl(C, sv);
        C->locals.count = saved_locals;
        C->scopes.count = saved_scopes;
        C->targets.count = saved_targets;
        C->cur_func = saved_func;
        C->cur_ret = saved_ret;
        C->top_stmt = saved_top;
    }
    s->state = 2;
}

/* Check the default value of member i of struct t (spec 3.8.1). It is part of
 * its file's top-level code, at the struct's position, so it may use the
 * globals declared before the struct. A scalar constant becomes the
 * member's compile-time value (Type.member is then a constant too). */
static void resolve_default(Checker *C, ec_Type *t, size_t i) {
    ec_Field *f = &t->fields[i];
    ec_FieldDecl *fd = f->fdecl;
    if (!f->has_default || f->dstate == 2) return;
    if (f->dstate == 1) {
        error_at(C, fd->init ? fd->init->span : f->span,
                 "the default value of '%s.%s' depends on itself", t->name, f->name);
        return;
    }
    f->dstate = 1;
    if (fd->init && !is_err(f->type)) {
        size_t saved_locals = C->locals.count, saved_scopes = C->scopes.count;
        size_t saved_targets = C->targets.count;
        ec_Sym *saved_func = C->cur_func;
        ec_Type *saved_ret = C->cur_ret;
        int saved_top = C->top_stmt;
        ec_Pos saved_pos = C->top_pos;
        Saved sv = enter_decl(C, t->decl);
        char ctx[160];
        C->locals.count = 0;
        C->scopes.count = 0;
        C->targets.count = 0;
        C->cur_func = NULL;
        C->cur_ret = NULL;
        /* It runs in the file's top-level code, at the struct's position. */
        C->top_stmt = 1;
        C->top_pos = t->decl->span.start;
        snprintf(ctx, sizeof ctx, "in the default value of '%s.%s'", t->name, f->name);
        if (check_expr_to(C, &fd->init, f->type, ctx) && fd->init->cv.kind != CV_NONE &&
            is_scalar(f->type) && f->type->kind != TY_STRING && f->type->kind != TY_BYTES)
            f->cv = fd->init->cv;
        leave_decl(C, sv);
        C->locals.count = saved_locals;
        C->scopes.count = saved_scopes;
        C->targets.count = saved_targets;
        C->cur_func = saved_func;
        C->cur_ret = saved_ret;
        C->top_stmt = saved_top;
        C->top_pos = saved_pos;
    }
    f->dstate = 2;
}

/* ---- format strings ------------------------------------------------------------------- */

static ec_Fmt *parse_format(Checker *C, ec_Expr *fmt_e) {
    const char *s = fmt_e->cv.s;
    size_t n = fmt_e->cv.slen, i = 0;
    EC_VEC(ec_FmtPiece) pieces = {NULL, 0, 0};
    ec_Fmt *f = (ec_Fmt *)alloc(C, sizeof *f);
    if (!f) return NULL;

    while (i < n) {
        ec_FmtPiece p;
        memset(&p, 0, sizeof p);
        if (s[i] != '%' || (i + 1 < n && s[i + 1] == '%')) {
            size_t start = i;
            if (s[i] == '%') {
                p.text = s + i;
                p.len = 1;
                i += 2;
            } else {
                while (i < n && s[i] != '%') i++;
                p.text = s + start;
                p.len = (uint32_t)(i - start);
            }
            EC_VEC_PUSH(C->A, &pieces, p, &C->vec_err);
            continue;
        }
        i++;
        p.is_arg = 1;
        p.width = -1;
        p.prec = -1;
        for (; i < n; i++) {
            if (s[i] == '-') p.flags |= EC_FMT_MINUS;
            else if (s[i] == '+') p.flags |= EC_FMT_PLUS;
            else if (s[i] == ' ') p.flags |= EC_FMT_SPACE;
            else if (s[i] == '0') p.flags |= EC_FMT_ZERO;
            else if (s[i] == '#') p.flags |= EC_FMT_HASH;
            else break;
        }
        if (i < n && s[i] >= '1' && s[i] <= '9') {
            p.width = 0;
            while (i < n && s[i] >= '0' && s[i] <= '9' && p.width < 1000)
                p.width = p.width * 10 + (s[i++] - '0');
        }
        if (i < n && s[i] == '.') {
            i++;
            p.prec = 0;
            while (i < n && s[i] >= '0' && s[i] <= '9' && p.prec < 1000)
                p.prec = p.prec * 10 + (s[i++] - '0');
        }
        if (i >= n || !strchr("diuxXofFeEgGsc", s[i]) || s[i] == '\0') {
            if (i < n && (s[i] == 'l' || s[i] == 'h' || s[i] == 'z')) {
                error_at(C, fmt_e->span,
                         "length modifiers like '%%%c' are not needed in EasyC formats; '%%d' "
                         "accepts any integer type",
                         s[i]);
            } else if (i < n && s[i] == '*') {
                error_at(C, fmt_e->span, "'*' width and precision are not supported in formats");
            } else if (i < n) {
                error_at(C, fmt_e->span, "unknown format specifier '%%%c'", s[i]);
            } else {
                error_at(C, fmt_e->span, "incomplete format specifier at end of format string");
            }
            EC_VEC_FREE(C->A, &pieces);
            return NULL;
        }
        p.conv = s[i++];
        f->nargs++;
        EC_VEC_PUSH(C->A, &pieces, p, &C->vec_err);
    }
    f->count = (uint32_t)pieces.count;
    f->pieces = pieces.count ? (ec_FmtPiece *)ec_arena_dup(C->arena, pieces.items,
                                                           pieces.count * sizeof *pieces.items)
                             : NULL;
    EC_VEC_FREE(C->A, &pieces);
    return f;
}

/* ---- expressions ----------------------------------------------------------------------- */

static ec_Type *set_type(ec_Expr *e, ec_Type *t) {
    e->type = t;
    return t;
}

static int const_bool(const ec_Expr *e) {
    return e->cv.kind == CV_BOOL ? (int)e->cv.bits : -1;
}

/* Fold an integer binary operation. Returns 1 if folded, 0 if not foldable,
 * -1 after reporting an error. */
static int fold_int(Checker *C, ec_Expr *e, ec_TokKind op, ec_Expr *l, ec_Expr *r, ec_Type *t) {
    int untyped = t->kind == TY_UNTYPED_INT;
    int sgn = untyped || ec_ty_is_signed(t);
    unsigned bits = untyped ? 64 : ec_ty_int_bits(t);
    uint64_t a = l->cv.bits, b = r->cv.bits, res = 0;
    int ovf = 0;
    TN tn = tname(t);

    if (untyped && (l->cv.big || r->cv.big)) {
        error_at(C, e->span, "integer constant is too large for arithmetic (cast it to "
                             "'ulong' first)");
        return -1;
    }
    switch (op) {
    case TK_PLUS: case TK_MINUS: case TK_STAR:
        if (sgn) {
            int64_t ri;
            ovf = op == TK_PLUS   ? ec_ckd_add_i64(&ri, (int64_t)a, (int64_t)b)
                  : op == TK_MINUS ? ec_ckd_sub_i64(&ri, (int64_t)a, (int64_t)b)
                                   : ec_ckd_mul_i64(&ri, (int64_t)a, (int64_t)b);
            res = (uint64_t)ri;
        } else {
            if (op == TK_PLUS) {
                res = a + b;
                ovf = res < a;
            } else if (op == TK_MINUS) {
                res = a - b;
                ovf = a < b;
            } else {
                res = a * b;
                ovf = a != 0 && res / a != b;
            }
        }
        break;
    case TK_SLASH: case TK_PERCENT:
        if (b == 0) {
            error_at(C, e->span, "division by zero in constant expression");
            return -1;
        }
        if (sgn) {
            int64_t x = (int64_t)a, y = (int64_t)b;
            if (x == INT64_MIN && y == -1) {
                ovf = 1;
                break;
            }
            res = (uint64_t)(op == TK_SLASH ? x / y : x % y);
        } else {
            res = op == TK_SLASH ? a / b : a % b;
        }
        break;
    case TK_AMP: res = a & b; break;
    case TK_PIPE: res = a | b; break;
    case TK_CARET: res = a ^ b; break;
    case TK_SHL: case TK_SHR: {
        int rs = ec_ty_is_signed(r->type) || r->type->kind == TY_UNTYPED_INT;
        if ((rs && (int64_t)b < 0) || b >= bits) {
            error_at(C, e->span, "shift count %lld is out of range for '%s'",
                     rs ? (long long)(int64_t)b : (long long)b, tn.s);
            return -1;
        }
        if (op == TK_SHL) {
            res = a << b;
            if (sgn) {
                int64_t back = (int64_t)res >> b;
                ovf = back != (int64_t)a;
            }
        } else {
            res = sgn ? (uint64_t)((int64_t)a >> b) : a >> b;
        }
        break;
    }
    case TK_EQ: case TK_NE: case TK_LT: case TK_LE: case TK_GT: case TK_GE: {
        int c;
        if (sgn) c = (int64_t)a < (int64_t)b ? -1 : (int64_t)a > (int64_t)b;
        else c = a < b ? -1 : a > b;
        memset(&e->cv, 0, sizeof e->cv);
        e->cv.kind = CV_BOOL;
        e->cv.bits = op == TK_EQ ? c == 0 : op == TK_NE ? c != 0 : op == TK_LT ? c < 0
                     : op == TK_LE ? c <= 0 : op == TK_GT ? c > 0 : c >= 0;
        return 1;
    }
    default:
        return 0;
    }
    if (!ovf && !untyped && !ec_int_fits(res, sgn, t)) ovf = 1;
    if (ovf) {
        error_at(C, e->span, "constant expression overflows '%s'", untyped ? "long" : tn.s);
        return -1;
    }
    set_int_const(e, res);
    return 1;
}

static int fold_float(Checker *C, ec_Expr *e, ec_TokKind op, double a, double b, ec_Type *t) {
    double r;
    (void)C;
    switch (op) {
    case TK_PLUS: r = a + b; break;
    case TK_MINUS: r = a - b; break;
    case TK_STAR: r = a * b; break;
    case TK_SLASH: r = a / b; break;
    case TK_EQ: case TK_NE: case TK_LT: case TK_LE: case TK_GT: case TK_GE:
        memset(&e->cv, 0, sizeof e->cv);
        e->cv.kind = CV_BOOL;
        e->cv.bits = op == TK_EQ ? a == b : op == TK_NE ? a != b : op == TK_LT ? a < b
                     : op == TK_LE ? a <= b : op == TK_GT ? a > b : a >= b;
        return 1;
    default: return 0;
    }
    if (t->kind == TY_F32) r = (double)(float)r;
    memset(&e->cv, 0, sizeof e->cv);
    e->cv.kind = CV_FLOAT;
    e->cv.f = r;
    return 1;
}

static const char *op_name(ec_TokKind op) {
    return ec_tok_spelling(op);
}

static int is_comparison(ec_TokKind op) {
    return op == TK_EQ || op == TK_NE || op == TK_LT || op == TK_LE || op == TK_GT ||
           op == TK_GE;
}

/* Bring both operands of a binary operator to a common type. */
static ec_Type *unify(Checker *C, ec_Expr *e, ec_Expr **lp, ec_Expr **rp, ec_TokKind op) {
    ec_Type *lt = (*lp)->type, *rt = (*rp)->type;
    char hint[128];
    if (lt->kind == TY_NULL && rt->kind == TY_NULL) return lt;
    if (lt->kind == TY_NULL && (rt->kind == TY_PTR || rt->kind == TY_FUNC)) {
        *lp = wrap_conv(C, *lp, rt);
        return rt;
    }
    if (rt->kind == TY_NULL && (lt->kind == TY_PTR || lt->kind == TY_FUNC)) {
        *rp = wrap_conv(C, *rp, lt);
        return lt;
    }
    if (ec_ty_is_untyped(lt) && ec_ty_is_untyped(rt)) {
        if (lt->kind == TY_UNTYPED_FLOAT || rt->kind == TY_UNTYPED_FLOAT) {
            ec_Type *f = ty(C, TY_UNTYPED_FLOAT);
            if (lt->kind == TY_UNTYPED_INT) {
                const_convert(C, *lp, f);
                (*lp)->type = f;
            }
            if (rt->kind == TY_UNTYPED_INT) {
                const_convert(C, *rp, f);
                (*rp)->type = f;
            }
            return f;
        }
        return lt;
    }
    if (ec_ty_is_untyped(lt) && (ec_ty_is_numeric(rt))) {
        return coerce(C, lp, rt, "in this expression") ? rt : err_ty(C);
    }
    if (ec_ty_is_untyped(rt) && (ec_ty_is_numeric(lt))) {
        return coerce(C, rp, lt, "in this expression") ? lt : err_ty(C);
    }
    if (ec_ty_equal(lt, rt)) return lt;
    if (lt->kind == TY_ARRAY || rt->kind == TY_ARRAY || lt->kind == TY_DYNARRAY ||
        rt->kind == TY_DYNARRAY) {
        TN a = tname(lt), b = tname(rt);
        error_at(C, e->span, "mismatched types '%s' and '%s' for '%s'", a.s, b.s, op_name(op));
        return err_ty(C);
    }
    if (implicit_ok(rt, lt)) {
        *rp = wrap_conv(C, *rp, lt);
        return lt;
    }
    if (implicit_ok(lt, rt)) {
        *lp = wrap_conv(C, *lp, rt);
        return rt;
    }
    conversion_hint(lt, rt, hint, sizeof hint);
    if (ec_ty_is_untyped(lt) || ec_ty_is_untyped(rt)) hint[0] = '\0';
    {
        TN a = tname(lt), b = tname(rt);
        error_at(C, e->span, "mismatched types '%s' and '%s' for '%s'%s", a.s, b.s, op_name(op),
                 hint);
    }
    return err_ty(C);
}

static int op_allowed(ec_TokKind op, const ec_Type *t) {
    switch (op) {
    case TK_PLUS: return ec_ty_is_numeric(t) || ec_ty_is_untyped(t) || t->kind == TY_STRING;
    case TK_MINUS: case TK_STAR: case TK_SLASH:
        return ec_ty_is_numeric(t) || ec_ty_is_untyped(t);
    case TK_PERCENT: case TK_AMP: case TK_PIPE: case TK_CARET: case TK_SHL: case TK_SHR:
        return ec_ty_is_int(t) || t->kind == TY_UNTYPED_INT;
    case TK_EQ: case TK_NE:
        return ec_ty_is_numeric(t) || ec_ty_is_untyped(t) || t->kind == TY_BOOL ||
               t->kind == TY_CHAR || t->kind == TY_STRING || t->kind == TY_BYTES ||
               t->kind == TY_ENUM ||
               (t->kind == TY_STRUCT && t->plain) || t->kind == TY_PTR || t->kind == TY_FUNC ||
               t->kind == TY_NULL;
    case TK_LT: case TK_LE: case TK_GT: case TK_GE:
        return ec_ty_is_numeric(t) || ec_ty_is_untyped(t) || t->kind == TY_CHAR ||
               t->kind == TY_STRING;
    default: return 0;
    }
}

static void report_bad_operands(Checker *C, ec_Expr *e, ec_TokKind op, const ec_Type *t) {
    TN n = tname(t);
    if (t->kind == TY_STRUCT && (op == TK_EQ || op == TK_NE)) {
        error_at(C, e->span,
                 "'%s' is not defined for struct '%s' because it contains strings or dynamic "
                 "arrays; compare members instead",
                 op_name(op), n.s);
    } else if (op == TK_PERCENT && ec_ty_is_float(t)) {
        error_at(C, e->span, "'%%' requires integer operands, not '%s'", n.s);
    } else if (t->kind == TY_STRING && op != TK_PLUS) {
        error_at(C, e->span, "operator '%s' cannot be applied to strings", op_name(op));
    } else if (t->kind == TY_BYTES) {
        error_at(C, e->span, "operator '%s' cannot be applied to Bytes%s", op_name(op),
                 op == TK_PLUS ? " (join them with a BytesBuilder)" : "");
    } else if (t->kind == TY_PTR && (op == TK_PLUS || op == TK_MINUS)) {
        error_at(C, e->span, "pointer arithmetic is not supported; use an array or slice "
                             "index instead");
    } else if (t->kind == TY_PTR) {
        error_at(C, e->span, "pointers can only be compared with == and !=");
    } else if (t->kind == TY_SLICE && (op == TK_EQ || op == TK_NE)) {
        error_at(C, e->span, "slices cannot be compared with '%s'; compare their elements",
                 op_name(op));
    } else if (t->kind == TY_CHAR && (op == TK_PLUS || op == TK_MINUS)) {
        error_at(C, e->span,
                 "arithmetic on 'char' needs explicit casts, e.g. (char)((int)c + 1)");
    } else {
        error_at(C, e->span, "operator '%s' cannot be applied to '%s'", op_name(op), n.s);
    }
}

static ec_Type *check_binary(Checker *C, ec_Expr *e) {
    ec_TokKind op = e->u.binary.op;
    ec_Type *lt = check_expr(C, &e->u.binary.l);
    ec_Type *rt = check_expr(C, &e->u.binary.r);
    ec_Expr *l, *r;
    ec_Type *t;

    if (is_err(lt) || is_err(rt)) return set_type(e, err_ty(C));

    if (op == TK_ANDAND || op == TK_OROR) {
        int ok = coerce(C, &e->u.binary.l, ty(C, TY_BOOL), "as an operand of a logical operator");
        ok &= coerce(C, &e->u.binary.r, ty(C, TY_BOOL), "as an operand of a logical operator");
        if (!ok) return set_type(e, err_ty(C));
        l = e->u.binary.l;
        r = e->u.binary.r;
        if (const_bool(l) >= 0 && const_bool(r) >= 0) {
            memset(&e->cv, 0, sizeof e->cv);
            e->cv.kind = CV_BOOL;
            e->cv.bits = op == TK_ANDAND ? (l->cv.bits && r->cv.bits) : (l->cv.bits || r->cv.bits);
        }
        e->u.binary.optype = ty(C, TY_BOOL);
        return set_type(e, ty(C, TY_BOOL));
    }

    if ((op == TK_PLUS || op == TK_MINUS) && (lt->kind == TY_PTR || rt->kind == TY_PTR)) {
        report_bad_operands(C, e, op, lt->kind == TY_PTR ? lt : rt);
        return set_type(e, err_ty(C));
    }

    if (op == TK_SHL || op == TK_SHR) {
        if (!(rt->kind == TY_UNTYPED_INT || ec_ty_is_int(rt))) {
            TN n = tname(rt);
            error_at(C, e->u.binary.r->span, "shift count must be an integer, not '%s'", n.s);
            return set_type(e, err_ty(C));
        }
        if (!(lt->kind == TY_UNTYPED_INT && rt->kind == TY_UNTYPED_INT)) {
            default_type(C, &e->u.binary.l);
            default_type(C, &e->u.binary.r);
        }
        t = e->u.binary.l->type;
        if (!op_allowed(op, t)) {
            report_bad_operands(C, e, op, t);
            return set_type(e, err_ty(C));
        }
        l = e->u.binary.l;
        r = e->u.binary.r;
        if (l->cv.kind == CV_INT && r->cv.kind == CV_INT && fold_int(C, e, op, l, r, t) < 0)
            return set_type(e, err_ty(C));
        e->u.binary.optype = t;
        return set_type(e, t);
    }

    t = unify(C, e, &e->u.binary.l, &e->u.binary.r, op);
    if (is_err(t)) return set_type(e, t);
    if (t->kind == TY_ENUM && !ec_ty_equal(e->u.binary.l->type, e->u.binary.r->type)) {
        TN a = tname(e->u.binary.l->type), b = tname(e->u.binary.r->type);
        error_at(C, e->span, "cannot compare '%s' with '%s'", a.s, b.s);
        return set_type(e, err_ty(C));
    }
    if (!op_allowed(op, t)) {
        report_bad_operands(C, e, op, t);
        return set_type(e, err_ty(C));
    }
    l = e->u.binary.l;
    r = e->u.binary.r;
    e->u.binary.optype = t;

    /* constant folding */
    if (l->cv.kind != CV_NONE && r->cv.kind != CV_NONE) {
        if (l->cv.kind == CV_INT && r->cv.kind == CV_INT) {
            if (fold_int(C, e, op, l, r, t) < 0) return set_type(e, err_ty(C));
        } else if (l->cv.kind == CV_FLOAT && r->cv.kind == CV_FLOAT) {
            fold_float(C, e, op, l->cv.f, r->cv.f, t);
        } else if ((l->cv.kind == CV_BOOL || l->cv.kind == CV_CHAR) && l->cv.kind == r->cv.kind &&
                   is_comparison(op)) {
            uint64_t a = l->cv.bits, b = r->cv.bits;
            memset(&e->cv, 0, sizeof e->cv);
            e->cv.kind = CV_BOOL;
            e->cv.bits = op == TK_EQ ? a == b : op == TK_NE ? a != b : op == TK_LT ? a < b
                         : op == TK_LE ? a <= b : op == TK_GT ? a > b : a >= b;
        } else if (l->cv.kind == CV_STR && r->cv.kind == CV_STR) {
            if (op == TK_PLUS) {
                char *buf = (char *)alloc(C, l->cv.slen + r->cv.slen + 1);
                if (buf) {
                    memcpy(buf, l->cv.s, l->cv.slen);
                    memcpy(buf + l->cv.slen, r->cv.s, r->cv.slen);
                    memset(&e->cv, 0, sizeof e->cv);
                    e->cv.kind = CV_STR;
                    e->cv.s = buf;
                    e->cv.slen = l->cv.slen + r->cv.slen;
                }
            } else if (is_comparison(op)) {
                size_t m = l->cv.slen < r->cv.slen ? l->cv.slen : r->cv.slen;
                int c = memcmp(l->cv.s, r->cv.s, m);
                if (c == 0) c = l->cv.slen < r->cv.slen ? -1 : l->cv.slen > r->cv.slen;
                memset(&e->cv, 0, sizeof e->cv);
                e->cv.kind = CV_BOOL;
                e->cv.bits = op == TK_EQ ? c == 0 : op == TK_NE ? c != 0 : op == TK_LT ? c < 0
                             : op == TK_LE ? c <= 0 : op == TK_GT ? c > 0 : c >= 0;
            }
        }
    }
    if (is_comparison(op)) {
        /* Untyped operands of a comparison get their default type. */
        if (ec_ty_is_untyped(t)) {
            default_type(C, &e->u.binary.l);
            default_type(C, &e->u.binary.r);
            e->u.binary.optype = e->u.binary.l->type;
        }
        return set_type(e, ty(C, TY_BOOL));
    }
    return set_type(e, t);
}

static ec_Type *check_unary(Checker *C, ec_Expr *e) {
    ec_TokKind op = e->u.unary.op;
    ec_Type *t;
    ec_Expr *x;
    if (op == TK_AMP) {
        int ro = 0;
        t = check_expr(C, &e->u.unary.x);
        x = e->u.unary.x;
        if (is_err(t)) return set_type(e, t);
        if (x->kind == E_IDENT && x->u.ident.sym && x->u.ident.sym->kind == SYM_VAR &&
            x->u.ident.sym->cv.kind != CV_NONE) {
            error_at(C, e->span, "cannot take the address of constant '%s'",
                     x->u.ident.sym->name);
            return set_type(e, err_ty(C));
        }
        if (!lvalue_info(x, &ro)) {
            error_at(C, e->span, "cannot take the address of this expression (it is not a "
                                 "variable, member or element)");
            return set_type(e, err_ty(C));
        }
        if (is_array_like(t)) {
            TN n = tname(t);
            error_at(C, e->span, "cannot take the address of an array ('%s'); pass it as a "
                                 "slice (T name[]) instead",
                     n.s);
            return set_type(e, err_ty(C));
        }
        if (in_map_entry(x)) {
            map_entry_error(C, e->span, "take an address");
            return set_type(e, err_ty(C));
        }
        mark_addr_taken(x);
        return set_type(e, ptr_to(C, t, ro));
    }
    if (op == TK_STAR) {
        t = check_expr(C, &e->u.unary.x);
        if (is_err(t)) return set_type(e, t);
        if (t->kind != TY_PTR) {
            TN n = tname(t);
            error_at(C, e->span, "cannot dereference a value of type '%s' (it is not a pointer)",
                     n.s);
            return set_type(e, err_ty(C));
        }
        if (t->elem->opaque) {
            if (t->elem->decl)
                error_at(C, e->span, "cannot dereference a '%s *': it is a handle to an object "
                                     "of the host application (pass it to the host's functions)",
                         t->elem->name);
            else
                error_at(C, e->span, "cannot dereference a '%s *': it is a handle", t->elem->name);
            return set_type(e, err_ty(C));
        }
        return set_type(e, t->elem);
    }
    t = check_expr(C, &e->u.unary.x);
    x = e->u.unary.x;
    if (is_err(t)) return set_type(e, t);
    switch (op) {
    case TK_BANG:
        if (!coerce(C, &e->u.unary.x, ty(C, TY_BOOL), "as the operand of '!'"))
            return set_type(e, err_ty(C));
        x = e->u.unary.x;
        if (x->cv.kind == CV_BOOL) {
            e->cv = x->cv;
            e->cv.bits = !x->cv.bits;
        }
        return set_type(e, ty(C, TY_BOOL));
    case TK_MINUS: case TK_PLUS:
        if (!(ec_ty_is_numeric(t) || ec_ty_is_untyped(t))) {
            TN n = tname(t);
            error_at(C, e->span, "unary '%s' cannot be applied to '%s'", op_name(op), n.s);
            return set_type(e, err_ty(C));
        }
        if (op == TK_MINUS && ec_ty_is_unsigned(t)) {
            TN n = tname(t);
            error_at(C, e->span, "cannot negate a value of unsigned type '%s'", n.s);
            return set_type(e, err_ty(C));
        }
        if (op == TK_MINUS && x->cv.kind == CV_INT) {
            if (t->kind == TY_UNTYPED_INT && x->cv.big) {
                if (x->cv.bits == (uint64_t)1 << 63) {
                    set_int_const(e, x->cv.bits); /* INT64_MIN */
                } else {
                    error_at(C, e->span, "integer constant is too large");
                    return set_type(e, err_ty(C));
                }
            } else if ((int64_t)x->cv.bits == INT64_MIN ||
                       (t->kind != TY_UNTYPED_INT && !ec_int_fits((uint64_t)-(int64_t)x->cv.bits, 1, t))) {
                TN n = tname(t);
                error_at(C, e->span, "constant expression overflows '%s'", n.s);
                return set_type(e, err_ty(C));
            } else {
                set_int_const(e, (uint64_t)-(int64_t)x->cv.bits);
            }
        } else if (op == TK_MINUS && x->cv.kind == CV_FLOAT) {
            e->cv = x->cv;
            e->cv.f = -x->cv.f;
        } else if (op == TK_PLUS) {
            e->cv = x->cv;
        }
        return set_type(e, t);
    case TK_TILDE:
        if (!(ec_ty_is_int(t) || t->kind == TY_UNTYPED_INT)) {
            TN n = tname(t);
            error_at(C, e->span, "'~' requires an integer operand, not '%s'", n.s);
            return set_type(e, err_ty(C));
        }
        if (x->cv.kind == CV_INT) {
            set_int_const(e, t->kind == TY_UNTYPED_INT ? ~x->cv.bits : normalize_bits(~x->cv.bits, t));
        }
        return set_type(e, t);
    default:
        return set_type(e, err_ty(C));
    }
}

/* Checks that `e` can be assigned to. Reports and returns 0 if not. */
static int check_assignable(Checker *C, ec_Expr *e, const char *what) {
    switch (e->kind) {
    case E_IDENT: {
        ec_Sym *s = e->u.ident.sym;
        if (!s) return 0;
        if (s->kind == SYM_ENUM_MEMBER) {
            error_at(C, e->span, "cannot %s enum member '%s'", what, s->name);
            return 0;
        }
        if (s->kind != SYM_VAR) {
            error_at(C, e->span, "cannot %s '%s'", what, s->name);
            return 0;
        }
        if (s->is_const) {
            error_at(C, e->span, "cannot %s constant '%s'", what, s->name);
            note_at(C, s->span, "'%s' is declared const here", s->name);
            return 0;
        }
        return 1;
    }
    case E_MEMBER:
        if (e->u.member.field < 0) {
            if (e->u.member.x->type->kind == TY_MAP)
                error_at(C, e->span, "cannot %s '.len' (add and remove keys to change a map's "
                                     "length)",
                         what);
            else
                error_at(C, e->span, "cannot %s '.len' (use array_push, array_pop and friends "
                                     "to change a dynamic array's length)",
                         what);
            return 0;
        }
        if (e->u.member.arrow) {
            if (e->u.member.x->type->cnst) {
                error_at(C, e->span, "cannot %s a member through a pointer to const", what);
                return 0;
            }
            return 1;
        }
        return check_assignable(C, e->u.member.x, what);
    case E_UNARY:
        if (e->u.unary.op == TK_STAR) {
            if (e->u.unary.x->type->cnst) {
                error_at(C, e->span, "cannot %s a value through a pointer to const", what);
                return 0;
            }
            return 1;
        }
        error_at(C, e->span, "cannot %s this expression (it is not a variable, member or "
                             "element)",
                 what);
        return 0;
    case E_INDEX: {
        ec_Type *xt = e->u.index.x->type;
        if (xt->kind == TY_DYNARRAY || xt->kind == TY_MAP) return 1;
        if (xt->kind == TY_SLICE) {
            if (xt->cnst) {
                error_at(C, e->span, "cannot %s an element of a slice of const elements", what);
                return 0;
            }
            return 1;
        }
        if (xt->kind == TY_STRING) {
            error_at(C, e->span, "cannot %s a byte of a string: strings are immutable "
                                 "(build text with + or to_string)",
                     what);
            return 0;
        }
        if (xt->kind == TY_BYTES) {
            error_at(C, e->span, "cannot %s a byte of Bytes: Bytes are immutable (build them "
                                 "with a BytesBuilder)",
                     what);
            return 0;
        }
        return check_assignable(C, e->u.index.x, what);
    }
    case E_DEFAULT:
        error_at(C, e->span, "cannot %s '%s.%s': default values are immutable", what,
                 e->u.def.te->name, e->u.def.name);
        return 0;
    default:
        error_at(C, e->span, "cannot %s this expression (it is not a variable, member or "
                             "element)",
                 what);
        return 0;
    }
}

static int check_init(Checker *C, ec_InitList *il, ec_Type *t, ec_Span sp);
static int need_plain(Checker *C, ec_Type *t, ec_Span sp, const char *what);

static int pos_before(ec_Pos a, ec_Pos b) {
    return a.line < b.line || (a.line == b.line && a.col < b.col);
}

static ec_Type *check_ident(Checker *C, ec_Expr *e) {
    const char *name = e->u.ident.name;
    ec_Sym *s = lookup(C, name);
    if (!s) {
        {
            const char *sug = suggest_name(C, name, 0);
            if (sug) error_at(C, e->span, "undeclared identifier '%s'; did you mean '%s'?", name, sug);
            else error_at(C, e->span, "undeclared identifier '%s'", name);
        }
        return set_type(e, err_ty(C));
    }
    if (s->ambig_a) {
        report_ambiguous(C, e->span, s);
        return set_type(e, err_ty(C));
    }
    e->u.ident.sym = s;
    switch (s->kind) {
    case SYM_VAR:
        /* `auto` globals need their initializer for a type and constants
         * for their value; other globals are typed in the signature pass and
         * may refer to each other freely. */
        if (s->is_global && s->state != 2 &&
            (!s->type || te_var_const(s->decl->u.var.te)))
            resolve_global(C, s, e->span);
        /* Top-level code runs in order: a global of this file declared
         * further down is not initialized yet (compile-time constants are). */
        if (C->top_stmt && s->is_global && !s->from_host && C->unit &&
            s->unit == (int)(C->unit - C->units) && pos_before(C->top_pos, s->span.start) &&
            !(s->is_const && s->cv.kind != CV_NONE)) {
            error_at(C, e->span, "global '%s' is used before its declaration; top-level code "
                                 "runs in order",
                     name);
            note_at(C, s->span, "'%s' is declared here", name);
        }
        if (!s->type) return set_type(e, err_ty(C));
        if (s->is_const && s->cv.kind != CV_NONE) e->cv = s->cv;
        return set_type(e, s->type);
    case SYM_ENUM_MEMBER:
        if (s->type->state != 2) resolve_enum(C, s->type);
        if (s->state != 2) {
            error_at(C, e->span, "enum member '%s' is used before its value is known", s->name);
            return set_type(e, err_ty(C));
        }
        e->cv = s->cv;
        return set_type(e, s->type);
    case SYM_FUNC:
        if (s->host) {
            error_at(C, e->span, "'%s' is a native function of the host application and cannot "
                                 "be used as a function pointer; wrap it in a function of your "
                                 "own",
                     s->name);
            return set_type(e, err_ty(C));
        }
        if (!s->fntype) {
            ec_Type *ft = make_type(C, TY_FUNC);
            if (!ft) return set_type(e, err_ty(C));
            ft->ret = s->type ? s->type : err_ty(C);
            ft->fparams = s->params;
            ft->nfparams = s->nparams;
            ft->slots = 1;
            s->fntype = ft;
        }
        return set_type(e, s->fntype);
    case SYM_BUILTIN:
        error_at(C, e->span, "built-in function '%s' cannot be used as a value; wrap it in a "
                             "function of your own",
                 s->name);
        return set_type(e, err_ty(C));
    case SYM_TYPE:
        error_at(C, e->span, "'%s' is a type, not a value", s->name);
        return set_type(e, err_ty(C));
    }
    return set_type(e, err_ty(C));
}

static int check_args_count(Checker *C, ec_Expr *e, const char *name, size_t want_min,
                            size_t want_max) {
    size_t n = e->u.call.nargs;
    if (n < want_min || n > want_max) {
        if (want_min == want_max)
            error_at(C, e->span, "'%s' expects %u argument%s but %u %s given", name,
                     (unsigned)want_min, want_min == 1 ? "" : "s", (unsigned)n,
                     n == 1 ? "was" : "were");
        else
            error_at(C, e->span, "'%s' expects %u to %u arguments but %u %s given", name,
                     (unsigned)want_min, (unsigned)want_max, (unsigned)n, n == 1 ? "was" : "were");
        return 0;
    }
    return 1;
}

/* print, format and sb_appendf: args[first] is a literal format string and
 * the arguments follow it. */
static ec_Type *check_format_call(Checker *C, ec_Expr *e, size_t first, const char *name,
                                  ec_Type *result) {
    ec_Expr **args = e->u.call.args;
    size_t n = e->u.call.nargs, i, ai;
    ec_Fmt *f;
    if (n <= first) {
        error_at(C, e->span, "'%s' expects a format string", name);
        for (i = 0; i < n; i++) check_expr(C, &args[i]);
        return set_type(e, err_ty(C));
    }
    for (i = first; i < n; i++) check_expr(C, &args[i]);
    for (i = first; i < n; i++)
        if (is_err(args[i]->type)) return set_type(e, err_ty(C));
    if (args[first]->type->kind != TY_STRING || args[first]->cv.kind != CV_STR) {
        if (args[first]->type->kind == TY_STRING)
            error_at(C, args[first]->span,
                     "the format passed to '%s' must be a string literal (for a string "
                     "variable, use %s(%s\"%%s\", value))",
                     name, name, first ? "sb, " : "");
        else
            error_at(C, args[first]->span, "the format argument of '%s' must be a string literal",
                     name);
        return set_type(e, err_ty(C));
    }
    f = parse_format(C, args[first]);
    if (!f) return set_type(e, err_ty(C));
    if (f->nargs != n - first - 1) {
        error_at(C, e->span, "format string expects %u argument%s but %u %s given",
                 (unsigned)f->nargs, f->nargs == 1 ? "" : "s", (unsigned)(n - first - 1),
                 n - first - 1 == 1 ? "was" : "were");
        return set_type(e, err_ty(C));
    }
    ai = first + 1;
    for (i = 0; i < f->count; i++) {
        ec_FmtPiece *p = &f->pieces[i];
        ec_Expr **ap;
        ec_Type *at;
        if (!p->is_arg) continue;
        ap = &args[ai++];
        switch (p->conv) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o':
            default_type(C, ap);
            at = (*ap)->type;
            if (!ec_ty_is_int(at)) {
                TN tn = tname(at);
                const char *hint = ec_ty_is_float(at) ? " (use %f, %g or %e for floating-point)"
                                   : at->kind == TY_STRING ? " (use %s for strings)"
                                   : at->kind == TY_CHAR ? " (use %c for characters)"
                                   : at->kind == TY_ENUM ? " (cast enum values with (int))"
                                   : "";
                error_at(C, (*ap)->span, "'%%%c' expects an integer but the argument is '%s'%s",
                         p->conv, tn.s, hint);
            }
            break;
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G':
            if ((*ap)->type->kind == TY_UNTYPED_INT || (*ap)->type->kind == TY_UNTYPED_FLOAT)
                coerce(C, ap, ty(C, TY_F64), "");
            at = (*ap)->type;
            if (!ec_ty_is_float(at)) {
                TN tn = tname(at);
                error_at(C, (*ap)->span,
                         "'%%%c' expects a float or double but the argument is '%s'%s", p->conv,
                         tn.s, ec_ty_is_int(at) ? " (use %d for integers)" : "");
            }
            break;
        case 's':
            at = (*ap)->type;
            if (at->kind != TY_STRING && at->kind != TY_BOOL) {
                TN tn = tname(at);
                default_type(C, ap);
                error_at(C, (*ap)->span, "'%%s' expects a string or bool but the argument is "
                                         "'%s'%s",
                         tn.s, at->kind == TY_BYTES ? " (format it with bytes_to_hex)" : "");
            }
            break;
        case 'c':
            at = (*ap)->type;
            if (at->kind != TY_CHAR) {
                TN tn = tname(at);
                default_type(C, ap);
                error_at(C, (*ap)->span, "'%%c' expects a char but the argument is '%s'", tn.s);
            }
            break;
        default:
            break;
        }
    }
    e->u.call.fmt = f;
    return set_type(e, result);
}

/* Type for one letter of a library function signature (vm/stdlib.h). */
static ec_Type *sig_type(Checker *C, char c) {
    switch (c) {
    case 'v': return ty(C, TY_VOID);
    case 'b': return ty(C, TY_BOOL);
    case 'a': return ty(C, TY_I8);
    case 'h': return ty(C, TY_I16);
    case 'i': return ty(C, TY_I32);
    case 'l': return ty(C, TY_I64);
    case 'y': return ty(C, TY_U8);
    case 't': return ty(C, TY_U16);
    case 'u': return ty(C, TY_U32);
    case 'U': return ty(C, TY_U64);
    case 'f': return ty(C, TY_F32);
    case 'd': return ty(C, TY_F64);
    case 'c': return ty(C, TY_CHAR);
    case 's': return ty(C, TY_STRING);
    case 'S': {
        ec_Type *t = make_type(C, TY_DYNARRAY);
        if (!t) return err_ty(C);
        t->elem = ty(C, TY_STRING);
        t->slots = 1;
        t->has_dyn = 1;
        return t;
    }
    case 'Z': return slice_of(C, ty(C, TY_STRING), 1);
    case 'I': return ptr_to(C, ty(C, TY_I32), 0);
    case 'D': return ptr_to(C, ty(C, TY_F64), 0);
    case 'W': return ptr_to(C, C->sb_ty, 0);
    case 'w': return ptr_to(C, C->sb_ty, 1);
    case 'A': return ptr_to(C, C->arena_ty, 0);
    case 'B': return ty(C, TY_BYTES);
    case 'X': return ptr_to(C, C->bb_ty, 0);
    case 'x': return ptr_to(C, C->bb_ty, 1);
    case 'T': return ptr_to(C, ty(C, TY_STRING), 0);
    default: return err_ty(C);
    }
}

static ec_Type *check_native_call(Checker *C, ec_Expr *e, int idx, const char *name) {
    const char *sig = ec_natives[idx].sig;
    ec_Type *ret = sig_type(C, sig[0]);
    size_t np = strlen(sig) - 3, i; /* "R(" ... ")" */
    e->u.call.native = idx;
    if (!check_args_count(C, e, name, np, np)) {
        for (i = 0; i < e->u.call.nargs; i++) check_expr(C, &e->u.call.args[i]);
        return set_type(e, err_ty(C));
    }
    for (i = 0; i < np; i++) {
        char ctx[96];
        snprintf(ctx, sizeof ctx, "in argument %u of '%s'", (unsigned)(i + 1), name);
        check_expr_to(C, &e->u.call.args[i], sig_type(C, sig[2 + i]), ctx);
    }
    return set_type(e, ret);
}

/* Operands of abs/min/max/clamp: one common numeric type. */
static ec_Type *check_numeric_args(Checker *C, ec_Expr *e, size_t n, const char *name) {
    ec_Expr **args = e->u.call.args;
    ec_Type *t;
    size_t i;
    for (i = 0; i < n; i++)
        if (is_err(check_expr(C, &args[i]))) return err_ty(C);
    t = args[0]->type;
    for (i = 1; i < n; i++) {
        t = unify(C, e, &args[0], &args[i], TK_PLUS);
        if (is_err(t)) return t;
    }
    if (ec_ty_is_untyped(t)) {
        for (i = 0; i < n; i++) default_type(C, &args[i]);
        t = args[0]->type;
        for (i = 1; i < n; i++) {
            t = unify(C, e, &args[0], &args[i], TK_PLUS);
            if (is_err(t)) return t;
        }
    }
    for (i = 0; i < n; i++) {
        /* operands that were converted after an earlier unify */
        if (!ec_ty_equal(args[i]->type, t) && !coerce(C, &args[i], t, "")) return err_ty(C);
    }
    if (!ec_ty_is_numeric(t) && !(t->kind == TY_CHAR && n > 1)) {
        TN tn = tname(t);
        error_at(C, e->span, "'%s' needs numeric arguments, not '%s'", name, tn.s);
        return err_ty(C);
    }
    if (ec_ty_is_unsigned(t) && n == 1) {
        TN tn = tname(t);
        error_at(C, e->span, "'%s' of an unsigned value ('%s') is the value itself", name, tn.s);
        return err_ty(C);
    }
    return t;
}

static ec_Type *check_dynarr_arg(Checker *C, ec_Expr **ap, const char *fname) {
    ec_Type *t = check_expr(C, ap);
    if (is_err(t)) return t;
    if (t->kind != TY_DYNARRAY) {
        TN n = tname(t);
        error_at(C, (*ap)->span, "'%s' needs a dynamic array (declared T name[..]), not '%s'",
                 fname, n.s);
        return err_ty(C);
    }
    return t;
}

static ec_Type *check_map_arg(Checker *C, ec_Expr **ap, const char *fname) {
    ec_Type *t = check_expr(C, ap);
    if (is_err(t)) return t;
    if (t->kind != TY_MAP) {
        TN n = tname(t);
        error_at(C, (*ap)->span, "'%s' needs a map (declared V name[K]), not '%s'", fname, n.s);
        return err_ty(C);
    }
    return t;
}

/* map_has(m, k), map_get(m, k, &out), map_remove(m, k), map_clear(m). */
static ec_Type *check_map_call(Checker *C, ec_Expr *e, ec_Builtin b, const char *name) {
    ec_Expr **args = e->u.call.args;
    size_t n = b == BI_MAP_CLEAR ? 1 : b == BI_MAP_GET ? 3 : 2, i;
    ec_Type *t;
    int ok = 1;
    if (!check_args_count(C, e, name, n, n)) return set_type(e, err_ty(C));
    t = check_map_arg(C, &args[0], name);
    if (is_err(t)) {
        for (i = 1; i < n; i++) check_expr(C, &args[i]);
        return set_type(e, err_ty(C));
    }
    if (n > 1) ok &= check_expr_to(C, &args[1], t->key, "as a map key");
    if (b == BI_MAP_GET) {
        ec_Type *pt = check_expr(C, &args[2]);
        if (is_err(pt)) return set_type(e, err_ty(C));
        if (pt->kind != TY_PTR || pt->cnst || !ec_ty_equal(pt->elem, t->elem)) {
            TN pn = tname(pt), vn = tname(t->elem);
            error_at(C, args[2]->span, "map_get needs a pointer to the map's value type '%s' "
                                       "(map_get(m, key, &value)), not '%s'%s",
                     vn.s, pn.s,
                     pt->kind == TY_PTR && pt->cnst ? " (it points to const)" : "");
            return set_type(e, err_ty(C));
        }
    }
    if (!ok) return set_type(e, err_ty(C));
    return set_type(e, ty(C, b == BI_MAP_CLEAR ? TY_VOID : TY_BOOL));
}

static int check_index_arg(Checker *C, ec_Expr **ap, const char *what) {
    ec_Type *t = check_expr(C, ap);
    if (is_err(t)) return 0;
    default_type(C, ap);
    t = (*ap)->type;
    if (!ec_ty_is_int(t)) {
        TN n = tname(t);
        error_at(C, (*ap)->span, "%s must be an integer, not '%s'", what, n.s);
        return 0;
    }
    return 1;
}

/* ---- REPL value descriptors ------------------------------------------------------------ */

/* __repl_show(e) formats e's value at run time from a descriptor of its type
 * (vm/show.c), preceded by the type name and a newline:
 *   scalars   a h i l (int8..long) y t u U (byte..ulong) f d b c s
 *             x (Bytes)
 *   enum      e N : (name = value ,)*
 *   struct    { Name ; (field : D ,)* }   recursion: @k ; (the k-th enclosing struct, 0 = innermost)
 *   arrays    [N] D (fixed)   [] D (slice)   [.] D (dynamic)
 *   map       m K D (key, value)
 *   pointer   * D   (to a host handle type: o Name ;)
 *   other     F (function pointer)  B (StringBuilder buffer)  v (void) */
typedef struct DescBuf {
    ec_Alloc *A;
    EC_VEC(char) v;
    int err;
} DescBuf;

static void desc_puts(DescBuf *C, DescBuf *v, const char *str) {
    size_t n = strlen(str);
    (void)C;
    EC_VEC_RESERVE(v->A, &v->v, v->v.count + n + 1, &v->err);
    if (v->v.count + n + 1 > v->v.cap) return;
    memcpy(v->v.items + v->v.count, str, n);
    v->v.count += n;
}

static void describe(DescBuf *C, const ec_Type *t, DescBuf *v, const ec_Type **stack,
                     size_t depth) {
    char num[32];
    size_t i;
    if (v->v.count > 60000 || depth >= 64) { /* absurd types: show as void */
        desc_puts(C, v, "v");
        return;
    }
    switch (t->kind) {
    case TY_I8: desc_puts(C, v, "a"); return;
    case TY_I16: desc_puts(C, v, "h"); return;
    case TY_I32: desc_puts(C, v, "i"); return;
    case TY_I64: desc_puts(C, v, "l"); return;
    case TY_U8: desc_puts(C, v, "y"); return;
    case TY_U16: desc_puts(C, v, "t"); return;
    case TY_U32: desc_puts(C, v, "u"); return;
    case TY_U64: desc_puts(C, v, "U"); return;
    case TY_F32: desc_puts(C, v, "f"); return;
    case TY_F64: desc_puts(C, v, "d"); return;
    case TY_BOOL: desc_puts(C, v, "b"); return;
    case TY_CHAR: desc_puts(C, v, "c"); return;
    case TY_STRING: desc_puts(C, v, "s"); return;
    case TY_BYTES: desc_puts(C, v, "x"); return;
    case TY_FUNC: desc_puts(C, v, "F"); return;
    case TY_SBUF: desc_puts(C, v, "B"); return;
    case TY_ENUM:
        snprintf(num, sizeof num, "e%u:", (unsigned)t->nmembers);
        desc_puts(C, v, num);
        for (i = 0; i < t->nmembers; i++) {
            desc_puts(C, v, t->members[i]->name);
            snprintf(num, sizeof num, "=%lld,", (long long)(int64_t)t->members[i]->cv.bits);
            desc_puts(C, v, num);
        }
        return;
    case TY_STRUCT:
        if (t->opaque) {
            desc_puts(C, v, "o");
            desc_puts(C, v, t->name);
            desc_puts(C, v, ";");
            return;
        }
        for (i = depth; i-- > 0;) {
            if (stack[i] == t) {
                snprintf(num, sizeof num, "@%u;", (unsigned)(depth - 1 - i));
                desc_puts(C, v, num);
                return;
            }
        }
        stack[depth] = t;
        desc_puts(C, v, "{");
        desc_puts(C, v, t->name);
        desc_puts(C, v, ";");
        for (i = 0; i < t->nfields; i++) {
            desc_puts(C, v, t->fields[i].name);
            desc_puts(C, v, ":");
            describe(C, t->fields[i].type, v, stack, depth + 1);
            desc_puts(C, v, ",");
        }
        desc_puts(C, v, "}");
        return;
    case TY_ARRAY:
        snprintf(num, sizeof num, "[%u]", (unsigned)t->len);
        desc_puts(C, v, num);
        describe(C, t->elem, v, stack, depth);
        return;
    case TY_SLICE:
        desc_puts(C, v, "[]");
        describe(C, t->elem, v, stack, depth);
        return;
    case TY_DYNARRAY:
        desc_puts(C, v, "[.]");
        describe(C, t->elem, v, stack, depth);
        return;
    case TY_MAP:
        desc_puts(C, v, "m");
        describe(C, t->key, v, stack, depth);
        describe(C, t->elem, v, stack, depth);
        return;
    case TY_PTR:
        desc_puts(C, v, "*");
        describe(C, t->elem, v, stack, depth);
        return;
    default:
        desc_puts(C, v, "v");
        return;
    }
}

/* The descriptor of type t, preceded by its name and a newline (sema/check.h). */
char *ec_type_show_desc(ec_Alloc *A, const ec_Type *t) {
    const ec_Type *stack[64];
    DescBuf b;
    TN n = tname(t);
    char *out = NULL;
    memset(&b, 0, sizeof b);
    b.A = A;
    desc_puts(&b, &b, n.s);
    desc_puts(&b, &b, "\n");
    describe(&b, t, &b, stack, 0);
    if (!b.err) out = (char *)ec_mem_alloc(A, b.v.count + 1);
    if (out) {
        if (b.v.count) memcpy(out, b.v.items, b.v.count);
        out[b.v.count] = '\0';
    }
    EC_VEC_FREE(A, &b.v);
    return out;
}

static const char *show_desc(Checker *C, const ec_Type *t) {
    char *d = ec_type_show_desc(C->A, t), *out;
    size_t len;
    if (!d) {
        C->vec_err = 1;
        return NULL;
    }
    len = strlen(d);
    out = (char *)alloc(C, len + 1);
    if (out) memcpy(out, d, len + 1);
    ec_mem_free(C->A, d, len + 1);
    return out;
}

static ec_Type *check_repl_builtin(Checker *C, ec_Expr *e, ec_Builtin b, const char *name) {
    ec_Expr **args = e->u.call.args;
    ec_Type *t;
    if (!C->unit || !C->unit->ast->layered) {
        error_at(C, e->u.call.callee->span, "undeclared identifier '%s'", name);
        return set_type(e, err_ty(C));
    }
    if (!check_args_count(C, e, name, 1, 1)) return set_type(e, err_ty(C));
    t = check_expr(C, &args[0]);
    if (is_err(t)) return set_type(e, err_ty(C));
    if (t->kind != TY_VOID) {
        default_type(C, &args[0]);
        t = args[0]->type;
    }
    if (t->kind == TY_NULL) t = ty(C, TY_VOID); /* show NULL as nothing special */
    if (b == BI_REPL_TYPEOF) {
        TN n = tname(t);
        size_t len = strlen(n.s);
        char *str = (char *)alloc(C, len + 1);
        if (!str) return set_type(e, err_ty(C));
        memcpy(str, n.s, len + 1);
        e->cv.kind = CV_STR;
        e->cv.s = str;
        e->cv.slen = len;
        return set_type(e, ty(C, TY_STRING));
    }
    if (args[0]->kind == E_ASSIGN || args[0]->kind == E_INCDEC) {
        e->u.call.show = NULL; /* run for its effect: nothing to show */
        return set_type(e, ty(C, TY_STRING));
    }
    e->u.call.show = show_desc(C, t);
    if (!e->u.call.show) return set_type(e, err_ty(C));
    return set_type(e, ty(C, TY_STRING));
}

static ec_Type *check_builtin_call(Checker *C, ec_Expr *e, ec_Builtin b, const char *name) {
    ec_Expr **args = e->u.call.args;
    ec_Type *t;
    e->u.call.builtin = b;
    switch (b) {
    case BI_REPL_SHOW: case BI_REPL_TYPEOF:
        return check_repl_builtin(C, e, b, name);
    case BI_PRINT:
        return check_format_call(C, e, 0, "print", ty(C, TY_VOID));
    case BI_FORMAT:
        return check_format_call(C, e, 0, "format", ty(C, TY_STRING));
    case BI_SB_APPENDF:
        if (e->u.call.nargs < 1) {
            error_at(C, e->span, "'sb_appendf' expects a StringBuilder pointer and a format");
            return set_type(e, err_ty(C));
        }
        if (!check_expr_to(C, &args[0], ptr_to(C, C->sb_ty, 0), "in argument 1 of 'sb_appendf'")) {
            size_t k;
            for (k = 1; k < e->u.call.nargs; k++) check_expr(C, &args[k]);
            return set_type(e, err_ty(C));
        }
        return check_format_call(C, e, 1, "sb_appendf", ty(C, TY_VOID));
    case BI_NATIVE:
        return set_type(e, err_ty(C)); /* handled by check_native_call */
    case BI_COPY: {
        ec_Type *dt, *st;
        if (!check_args_count(C, e, name, 2, 2)) return set_type(e, err_ty(C));
        dt = check_expr(C, &args[0]);
        st = check_expr(C, &args[1]);
        if (is_err(dt) || is_err(st)) return set_type(e, err_ty(C));
        if (!is_array_like(dt) || !is_array_like(st)) {
            error_at(C, e->span, "'copy' needs two arrays or slices (copy(dst, src))");
            return set_type(e, err_ty(C));
        }
        if (!check_expr_to(C, &args[0], slice_of(C, dt->elem, 0), "as the destination of 'copy'") ||
            !check_expr_to(C, &args[1], slice_of(C, dt->elem, 1), "as the source of 'copy'"))
            return set_type(e, err_ty(C));
        return set_type(e, ty(C, TY_VOID));
    }
    case BI_TO_BYTES:
        if (!check_args_count(C, e, name, 1, 1)) return set_type(e, err_ty(C));
        t = check_expr(C, &args[0]);
        if (is_err(t)) return set_type(e, err_ty(C));
        default_type(C, &args[0]);
        t = args[0]->type;
        if (!need_plain(C, t, args[0]->span, "to_bytes")) return set_type(e, err_ty(C));
        return set_type(e, ty(C, TY_BYTES));
    case BI_FROM_BYTES: {
        ec_Type *pt;
        if (!check_args_count(C, e, name, 2, 2)) return set_type(e, err_ty(C));
        if (!check_expr_to(C, &args[0], ty(C, TY_BYTES), "in argument 1 of 'from_bytes'")) {
            check_expr(C, &args[1]);
            return set_type(e, err_ty(C));
        }
        pt = check_expr(C, &args[1]);
        if (is_err(pt)) return set_type(e, err_ty(C));
        if (pt->kind != TY_PTR || pt->cnst) {
            TN n = tname(pt);
            error_at(C, args[1]->span, "from_bytes needs a pointer to the value to fill "
                                       "(from_bytes(data, &value)), not '%s'%s",
                     n.s, pt->kind == TY_PTR ? " (it points to const)" : "");
            return set_type(e, err_ty(C));
        }
        if (!need_plain(C, pt->elem, args[1]->span, "from_bytes")) return set_type(e, err_ty(C));
        return set_type(e, ty(C, TY_BOOL));
    }
    case BI_ABS:
        if (!check_args_count(C, e, name, 1, 1)) return set_type(e, err_ty(C));
        return set_type(e, check_numeric_args(C, e, 1, name));
    case BI_MIN: case BI_MAX:
        if (!check_args_count(C, e, name, 2, 2)) return set_type(e, err_ty(C));
        return set_type(e, check_numeric_args(C, e, 2, name));
    case BI_CLAMP:
        if (!check_args_count(C, e, name, 3, 3)) return set_type(e, err_ty(C));
        return set_type(e, check_numeric_args(C, e, 3, name));
    case BI_TO_STRING:
        if (!check_args_count(C, e, name, 1, 1)) return set_type(e, err_ty(C));
        t = check_expr(C, &args[0]);
        if (is_err(t)) return set_type(e, err_ty(C));
        default_type(C, &args[0]);
        t = args[0]->type;
        if (!(ec_ty_is_numeric(t) || t->kind == TY_BOOL || t->kind == TY_CHAR ||
              t->kind == TY_STRING)) {
            TN n = tname(t);
            error_at(C, args[0]->span, "to_string cannot format a value of type '%s'%s", n.s,
                     t->kind == TY_ENUM    ? " (cast enum values with (int))"
                     : t->kind == TY_BYTES ? " (use bytes_to_hex)"
                                           : "");
            return set_type(e, err_ty(C));
        }
        return set_type(e, ty(C, TY_STRING));
    case BI_ASSERT:
        if (!check_args_count(C, e, name, 1, 2)) return set_type(e, err_ty(C));
        check_expr_to(C, &args[0], ty(C, TY_BOOL), "as the condition of 'assert'");
        if (e->u.call.nargs == 2)
            check_expr_to(C, &args[1], ty(C, TY_STRING), "as the message of 'assert'");
        return set_type(e, ty(C, TY_VOID));
    case BI_MAP_HAS: case BI_MAP_GET: case BI_MAP_REMOVE: case BI_MAP_CLEAR:
        return check_map_call(C, e, b, name);
    case BI_ARRAY_PUSH:
        if (!check_args_count(C, e, name, 2, 2)) return set_type(e, err_ty(C));
        t = check_dynarr_arg(C, &args[0], name);
        if (is_err(t)) return set_type(e, err_ty(C));
        check_expr_to(C, &args[1], t->elem, "in argument 2 of 'array_push'");
        return set_type(e, ty(C, TY_VOID));
    case BI_ARRAY_POP:
        if (!check_args_count(C, e, name, 1, 1)) return set_type(e, err_ty(C));
        t = check_dynarr_arg(C, &args[0], name);
        if (is_err(t)) return set_type(e, err_ty(C));
        return set_type(e, t->elem);
    case BI_ARRAY_INSERT:
        if (!check_args_count(C, e, name, 3, 3)) return set_type(e, err_ty(C));
        t = check_dynarr_arg(C, &args[0], name);
        check_index_arg(C, &args[1], "the index");
        if (is_err(t)) return set_type(e, err_ty(C));
        check_expr_to(C, &args[2], t->elem, "in argument 3 of 'array_insert'");
        return set_type(e, ty(C, TY_VOID));
    case BI_ARRAY_REMOVE:
        if (!check_args_count(C, e, name, 2, 2)) return set_type(e, err_ty(C));
        t = check_dynarr_arg(C, &args[0], name);
        check_index_arg(C, &args[1], "the index");
        return set_type(e, ty(C, TY_VOID));
    case BI_ARRAY_CLEAR:
        if (!check_args_count(C, e, name, 1, 1)) return set_type(e, err_ty(C));
        check_dynarr_arg(C, &args[0], name);
        return set_type(e, ty(C, TY_VOID));
    case BI_WRAPPING_ADD: case BI_WRAPPING_SUB: case BI_WRAPPING_MUL: {
        ec_Type *lt, *rt;
        if (!check_args_count(C, e, name, 2, 2)) return set_type(e, err_ty(C));
        lt = check_expr(C, &args[0]);
        rt = check_expr(C, &args[1]);
        if (is_err(lt) || is_err(rt)) return set_type(e, err_ty(C));
        t = unify(C, e, &args[0], &args[1], TK_PLUS);
        if (is_err(t)) return set_type(e, t);
        if (ec_ty_is_untyped(t)) {
            default_type(C, &args[0]);
            default_type(C, &args[1]);
            t = args[0]->type;
        }
        if (!ec_ty_is_int(t)) {
            TN n = tname(t);
            error_at(C, e->span, "'%s' needs integer operands, not '%s'", name, n.s);
            return set_type(e, err_ty(C));
        }
        return set_type(e, t);
    }
    default:
        return set_type(e, err_ty(C));
    }
}

#define MAX_DELEGATE_DEPTH 64

static const ec_Field *delegate_field(const ec_Type *st) {
    size_t i;
    for (i = 0; i < st->nfields; i++)
        if (st->fields[i].delegate) return &st->fields[i];
    return NULL;
}

static int has_field(const ec_Type *st, const char *name) {
    size_t i;
    for (i = 0; i < st->nfields; i++)
        if (st->fields[i].name == name) return 1;
    return 0;
}

/* A method call on struct `st` naming a member it lacks: follow its
 * [[delegate]] chain to the first struct that has it, and rewrite the callee
 * x.m / p->m into x.d1->...->dN->m. Returns N, or 0 when nothing changed
 * (check_member then reports the missing member on `st` itself). */
static unsigned resolve_delegates(Checker *C, ec_Expr *mem, ec_Type *st) {
    const ec_Field *path[MAX_DELEGATE_DEPTH];
    const ec_Type *seen[MAX_DELEGATE_DEPTH + 1];
    const char *name = mem->u.member.name;
    unsigned n = 0, i, k;
    ec_Type *cur = st;
    ec_Expr *x;

    resolve_struct(C, cur);
    if (has_field(cur, name)) return 0;
    seen[0] = cur;
    for (;;) {
        const ec_Field *d = delegate_field(cur);
        if (!d || n == MAX_DELEGATE_DEPTH) return 0;
        cur = d->type->elem;
        for (k = 0; k <= n; k++)
            if (seen[k] == cur) return 0; /* a delegate cycle without the member */
        path[n++] = d;
        seen[n] = cur;
        resolve_struct(C, cur);
        if (has_field(cur, name)) break;
    }
    /* x.m becomes x.d1->d2->...->m; each new node is checked with the callee. */
    x = mem->u.member.x;
    for (i = 0; i < n; i++) {
        ec_Expr *hop = (ec_Expr *)alloc(C, sizeof *hop);
        if (!hop) return 0;
        hop->kind = E_MEMBER;
        hop->span = mem->span;
        hop->u.member.x = x;
        hop->u.member.name = path[i]->name;
        hop->u.member.name_span = mem->u.member.name_span;
        hop->u.member.arrow = i == 0 ? mem->u.member.arrow : 1;
        x = hop;
    }
    mem->u.member.x = x;
    mem->u.member.arrow = 1;
    return n;
}

/* x.:m(args) / p->:m(args): the parser built callee = x.m / p->m and
 * args[0] = &x / p. The method must be a function-pointer member whose first
 * parameter is a pointer to the receiver's struct type. */
static ec_Type *check_method_call(Checker *C, ec_Expr *e) {
    ec_Expr *mem = e->u.call.callee;
    ec_Expr *recv = mem->u.member.x;
    const char *op = e->u.call.method == 2 ? "->:" : ".:";
    size_t i, n = e->u.call.nargs;
    ec_Type *ft, *st, *rt, *p0;

    rt = check_expr(C, &mem->u.member.x);
    if (is_err(rt)) goto fail;
    if (e->u.call.method == 2) {
        if (rt->kind != TY_PTR || rt->elem->kind != TY_STRUCT) {
            TN tn = tname(rt);
            error_at(C, recv->span, "'->:' needs a pointer to a struct, but this is '%s'%s",
                     tn.s, rt->kind == TY_STRUCT ? "; use '.:' on a struct value" : "");
            goto fail;
        }
        st = rt->elem;
    } else {
        if (rt->kind != TY_STRUCT) {
            TN tn = tname(rt);
            error_at(C, recv->span, "'.:' needs a struct value, but this is '%s'%s", tn.s,
                     rt->kind == TY_PTR && rt->elem->kind == TY_STRUCT
                         ? "; use '->:' on a pointer"
                         : "");
            goto fail;
        }
        st = rt;
        {
            int ro = 0;
            if (!lvalue_info(recv, &ro)) {
                error_at(C, recv->span,
                         "'.:' passes the receiver's address, so it needs a variable, member or "
                         "element; store this value in a variable first");
                goto fail;
            }
        }
    }
    e->u.call.delegates = resolve_delegates(C, mem, st);
    ft = check_expr(C, &e->u.call.callee); /* field lookup and its errors */
    if (is_err(ft)) goto fail;
    if (ft->kind != TY_FUNC) {
        TN tn = tname(ft);
        error_at(C, mem->u.member.name_span,
                 "'%s' needs a method (a function-pointer member), but '%s' is '%s'", op,
                 mem->u.member.name, tn.s);
        goto fail;
    }
    p0 = ft->nfparams ? ft->fparams[0] : NULL;
    if (!p0 || p0->kind != TY_PTR || !ec_ty_equal(p0->elem, st)) {
        TN tn = tname(ft);
        error_at(C, mem->u.member.name_span,
                 "'%s' can only call a method whose first parameter is a pointer to '%s'; "
                 "'%s' is '%s'",
                 op, st->name, mem->u.member.name, tn.s);
        goto fail;
    }
    if (n != ft->nfparams) {
        error_at(C, e->span, "method '%s' expects %u argument%s after the receiver but %u %s given",
                 mem->u.member.name, (unsigned)(ft->nfparams - 1), ft->nfparams == 2 ? "" : "s",
                 (unsigned)(n - 1), n == 2 ? "was" : "were");
        for (i = 1; i < n; i++) check_expr(C, &e->u.call.args[i]);
        return set_type(e, ft->ret);
    }
    {
        char ctx[96];
        snprintf(ctx, sizeof ctx, "as the receiver of '%s%s'", op, mem->u.member.name);
        /* For '.:' this is &x: check_unary rejects non-lvalues, map entries, ... */
        if (!check_expr_to(C, &e->u.call.args[0], p0, ctx)) {
            for (i = 1; i < n; i++) check_expr(C, &e->u.call.args[i]);
            return set_type(e, ft->ret);
        }
    }
    for (i = 1; i < n; i++) {
        char ctx[96];
        snprintf(ctx, sizeof ctx, "in argument %u of method '%s'", (unsigned)i,
                 mem->u.member.name);
        check_expr_to(C, &e->u.call.args[i], ft->fparams[i], ctx);
    }
    return set_type(e, ft->ret);
fail:
    for (i = 1; i < n; i++) check_expr(C, &e->u.call.args[i]);
    return set_type(e, err_ty(C));
}

static ec_Type *check_call(Checker *C, ec_Expr *e) {
    ec_Expr *callee = e->u.call.callee;
    ec_Sym *s;
    size_t i, n = e->u.call.nargs;

    if (e->u.call.method) return check_method_call(C, e);
    s = callee->kind == E_IDENT ? lookup(C, callee->u.ident.name) : NULL;
    if (s && s->ambig_a) s = NULL; /* check_ident reports it */
    if (!s || (s->kind != SYM_FUNC && s->kind != SYM_BUILTIN)) {
        /* A call through a function pointer. */
        ec_Type *ft;
        if (callee->kind == E_IDENT && !s) {
            check_ident(C, callee); /* reports undeclared + suggestion */
            for (i = 0; i < n; i++) check_expr(C, &e->u.call.args[i]);
            return set_type(e, err_ty(C));
        }
        ft = check_expr(C, &e->u.call.callee);
        if (is_err(ft)) {
            for (i = 0; i < n; i++) check_expr(C, &e->u.call.args[i]);
            return set_type(e, err_ty(C));
        }
        if (ft->kind != TY_FUNC) {
            TN tn = tname(ft);
            if (s) error_at(C, callee->span, "'%s' is not a function", s->name);
            else error_at(C, callee->span, "cannot call a value of type '%s'", tn.s);
            for (i = 0; i < n; i++) check_expr(C, &e->u.call.args[i]);
            return set_type(e, err_ty(C));
        }
        if (n != ft->nfparams) {
            TN tn = tname(ft);
            error_at(C, e->span, "function pointer of type '%s' expects %u argument%s but %u %s "
                                 "given",
                     tn.s, (unsigned)ft->nfparams, ft->nfparams == 1 ? "" : "s", (unsigned)n,
                     n == 1 ? "was" : "were");
            for (i = 0; i < n; i++) check_expr(C, &e->u.call.args[i]);
            return set_type(e, ft->ret);
        }
        for (i = 0; i < n; i++) {
            char ctx[64];
            snprintf(ctx, sizeof ctx, "in argument %u", (unsigned)(i + 1));
            check_expr_to(C, &e->u.call.args[i], ft->fparams[i], ctx);
        }
        return set_type(e, ft->ret);
    }
    callee->u.ident.sym = s;
    if (s->kind == SYM_BUILTIN) {
        if (s->builtin == BI_NATIVE) {
            e->u.call.builtin = s->builtin;
            return check_native_call(C, e, s->native, s->name);
        }
        return check_builtin_call(C, e, s->builtin, s->name);
    }

    e->u.call.func = s;
    if (n != s->nparams) {
        error_at(C, e->span, "'%s' expects %u argument%s but %u %s given", s->name,
                 (unsigned)s->nparams, s->nparams == 1 ? "" : "s", (unsigned)n,
                 n == 1 ? "was" : "were");
        note_at(C, s->span, "'%s' is declared here", s->name);
        for (i = 0; i < n; i++) check_expr(C, &e->u.call.args[i]);
        return set_type(e, s->type ? s->type : err_ty(C));
    }
    for (i = 0; i < n; i++) {
        char ctx[96];
        snprintf(ctx, sizeof ctx, "in argument %u of '%s'", (unsigned)(i + 1), s->name);
        check_expr_to(C, &e->u.call.args[i], s->params[i] ? s->params[i] : err_ty(C), ctx);
    }
    return set_type(e, s->type ? s->type : err_ty(C));
}

static ec_Type *check_member(Checker *C, ec_Expr *e) {
    ec_Type *t = check_expr(C, &e->u.member.x);
    const char *name = e->u.member.name;
    size_t i;
    if (is_err(t)) return set_type(e, t);
    if (e->u.member.arrow) {
        if (t->kind != TY_PTR) {
            TN n = tname(t);
            error_at(C, e->span, "'->' needs a pointer, but this is '%s'%s", n.s,
                     t->kind == TY_STRUCT ? "; use '.' to access members of a struct value" : "");
            return set_type(e, err_ty(C));
        }
        t = t->elem;
        if (t->kind != TY_STRUCT) {
            TN n = tname(e->u.member.x->type);
            error_at(C, e->u.member.name_span, "'%s' does not point to a struct", n.s);
            return set_type(e, err_ty(C));
        }
    } else if (t->kind == TY_PTR && t->elem->kind == TY_STRUCT) {
        error_at(C, e->span, "'%s' is a pointer; use '->' to access members through it",
                 e->u.member.x->kind == E_IDENT ? e->u.member.x->u.ident.name : "this");
        return set_type(e, err_ty(C));
    }
    if (t->kind == TY_STRUCT) {
        for (i = 0; i < t->nfields; i++) {
            if (t->fields[i].name == name) {
                e->u.member.field = (int)i;
                return set_type(e, t->fields[i].type);
            }
        }
        {
            const char *sug = suggest_field(t, name);
            if (sug)
                error_at(C, e->u.member.name_span,
                         "struct '%s' has no member named '%s'; did you mean '%s'?", t->name,
                         name, sug);
            else
                error_at(C, e->u.member.name_span, "struct '%s' has no member named '%s'",
                         t->name, name);
        }
        return set_type(e, err_ty(C));
    }
    if ((is_array_like(t) || is_strlike(t) || t->kind == TY_MAP) && strcmp(name, "len") == 0) {
        e->u.member.field = -1;
        if (t->kind == TY_ARRAY) set_int_const(e, t->len);
        else if (t->kind == TY_STRING && e->u.member.x->cv.kind == CV_STR)
            set_int_const(e, e->u.member.x->cv.slen);
        return set_type(e, ty(C, TY_I32));
    }
    {
        TN n = tname(t);
        if (is_array_like(t) || is_strlike(t) || t->kind == TY_MAP)
            error_at(C, e->u.member.name_span, "'%s' has no member named '%s' (only '.len')", n.s,
                     name);
        else
            error_at(C, e->u.member.name_span, "'%s' has no members (it is not a struct)", n.s);
    }
    return set_type(e, err_ty(C));
}

/* Type.member: the member's default value (spec 3.8.1). It is not an lvalue:
 * defaults are immutable. */
static ec_Type *check_default(Checker *C, ec_Expr *e) {
    ec_Type *t = resolve_te(C, e->u.def.te);
    const char *name = e->u.def.name;
    size_t i;
    if (!t || is_err(t)) return set_type(e, err_ty(C));
    if (t->kind != TY_STRUCT || t->opaque) {
        TN n = tname(t);
        error_at(C, e->span, "'%s' is not a struct; only struct members have default values "
                             "('%s.%s')",
                 n.s, n.s, name);
        return set_type(e, err_ty(C));
    }
    resolve_struct(C, t);
    for (i = 0; i < t->nfields; i++) {
        const ec_Field *f = &t->fields[i];
        if (f->name != name) continue;
        if (!f->has_default) {
            error_at(C, e->u.def.name_span,
                     "member '%s' of struct '%s' has no default value (give it one with "
                     "'= value' in the struct)",
                     name, t->name);
            return set_type(e, err_ty(C));
        }
        e->u.def.field = (int)i;
        e->u.def.st = t;
        resolve_default(C, t, i);
        if (f->cv.kind != CV_NONE) {
            e->cv = f->cv;
        } else if (!f->fdecl->method && C->top_stmt && C->unit && t->decl &&
                   t->decl->unit == (int)(C->unit - C->units) &&
                   pos_before(C->top_pos, t->decl->span.start)) {
            /* Like a global: computed when top-level code reaches the struct. */
            error_at(C, e->span, "the default value of '%s.%s' is used before struct '%s' is "
                                 "declared; top-level code runs in order",
                     t->name, name, t->name);
            note_at(C, t->decl->name_span, "'%s' is declared here", t->name);
        }
        return set_type(e, f->type);
    }
    {
        const char *sug = suggest_field(t, name);
        if (sug)
            error_at(C, e->u.def.name_span,
                     "struct '%s' has no member named '%s'; did you mean '%s'?", t->name, name,
                     sug);
        else
            error_at(C, e->u.def.name_span, "struct '%s' has no member named '%s'", t->name,
                     name);
    }
    return set_type(e, err_ty(C));
}

static ec_Type *check_index(Checker *C, ec_Expr *e) {
    ec_Type *t = check_expr(C, &e->u.index.x);
    int ok;
    if (t->kind == TY_MAP) {
        if (!check_expr_to(C, &e->u.index.idx, t->key, "as a map key"))
            return set_type(e, err_ty(C));
        return set_type(e, t->elem);
    }
    ok = check_index_arg(C, &e->u.index.idx, "an array index");
    ec_Expr *idx = e->u.index.idx;
    if (is_err(t) || !ok) return set_type(e, err_ty(C));
    if (is_array_like(t) || is_strlike(t)) {
        if (idx->cv.kind == CV_INT) {
            int neg = ec_ty_is_signed(idx->type) && (int64_t)idx->cv.bits < 0;
            if (neg || (t->kind == TY_ARRAY && idx->cv.bits >= t->len)) {
                TN n = tname(t);
                error_at(C, idx->span, "index %lld is out of range for '%s'",
                         (long long)(int64_t)idx->cv.bits, n.s);
                return set_type(e, err_ty(C));
            }
        }
        if (is_strlike(t)) return set_type(e, ty(C, TY_U8));
        return set_type(e, t->elem);
    }
    {
        TN n = tname(t);
        error_at(C, e->span, "cannot index a value of type '%s'%s", n.s,
                 t->kind == TY_PTR ? " (pointers cannot be indexed; use a slice T name[])" : "");
    }
    return set_type(e, err_ty(C));
}

static ec_Type *check_slice(Checker *C, ec_Expr *e) {
    ec_Type *t = check_expr(C, &e->u.slice.x);
    int ok = 1;
    if (e->u.slice.lo) ok &= check_index_arg(C, &e->u.slice.lo, "a slice bound");
    if (e->u.slice.hi) ok &= check_index_arg(C, &e->u.slice.hi, "a slice bound");
    if (is_err(t) || !ok) return set_type(e, err_ty(C));
    if (is_strlike(t)) return set_type(e, t);
    if (t->kind == TY_ARRAY) {
        int ro = 0;
        if (in_map_entry(e->u.slice.x)) {
            map_entry_error(C, e->span, "slice an array");
            return set_type(e, err_ty(C));
        }
        if (lvalue_info(e->u.slice.x, &ro)) mark_addr_taken(e->u.slice.x);
        return set_type(e, slice_of(C, t->elem, ro));
    }
    if (t->kind == TY_DYNARRAY) return set_type(e, slice_of(C, t->elem, 0));
    if (t->kind == TY_SLICE) return set_type(e, t);
    {
        TN n = tname(t);
        error_at(C, e->span, "cannot slice a value of type '%s'", n.s);
    }
    return set_type(e, err_ty(C));
}

static ec_Type *check_cast(Checker *C, ec_Expr *e) {
    ec_Type *to = resolve_te(C, e->u.cast.te);
    ec_Type *from;
    ec_Expr *x;
    if (!to) {
        error_at(C, e->u.cast.te->span, "cannot cast to 'auto'");
        to = err_ty(C);
    }
    from = check_expr(C, &e->u.cast.x);
    if (is_err(to) || is_err(from)) return set_type(e, err_ty(C));
    x = e->u.cast.x;

    if (ec_ty_is_untyped(from) && !(from->kind == TY_UNTYPED_FLOAT && to->kind == TY_ENUM)) {
        /* (T)constant: convert and range-check now rather than at run time. */
        if (ec_ty_is_numeric(to) || to->kind == TY_CHAR || to->kind == TY_ENUM) {
            if (from->kind == TY_UNTYPED_FLOAT && to->kind == TY_CHAR) {
                error_at(C, e->span, "cannot cast a floating-point constant to 'char'");
                return set_type(e, err_ty(C));
            }
            goto fold;
        }
    }
    if (ec_ty_is_untyped(from)) {
        default_type(C, &e->u.cast.x);
        x = e->u.cast.x;
        from = x->type;
    }
    if (!explicit_ok(from, to)) {
        TN f = tname(from), t = tname(to);
        const char *hint = "";
        if (to->kind == TY_STRING) hint = " (use to_string() to format a value as text)";
        else if (from->kind == TY_STRING && ec_ty_is_numeric(to))
            hint = " (use parse_int or parse_double to read a number from text)";
        else if (from->kind == TY_PTR || to->kind == TY_PTR)
            hint = " (EasyC has no pointer casts)";
        else if (to->kind == TY_BOOL && ec_ty_is_numeric(from))
            hint = " (compare explicitly instead, e.g. x != 0)";
        error_at(C, e->span, "cannot cast '%s' to '%s'%s", f.s, t.s, hint);
        return set_type(e, err_ty(C));
    }
    if (x->cv.kind == CV_NONE) return set_type(e, to);

fold:
    e->cv = x->cv;
    e->type = from;
    if (!const_convert(C, e, to)) {
        TN n = tname(to);
        char v[40];
        if (x->cv.kind == CV_INT) {
            const_int_str(&x->cv, const_is_signed(x), v, sizeof v);
            error_at(C, e->span, "constant %s does not fit in '%s'", v, n.s);
        } else {
            error_at(C, e->span, "constant value is out of range for '%s'", n.s);
        }
        return set_type(e, err_ty(C));
    }
    if (to->kind == TY_ENUM) {
        size_t i;
        int found = 0;
        resolve_enum(C, to);
        for (i = 0; i < to->nmembers; i++)
            if (to->members[i]->cv.bits == e->cv.bits) found = 1;
        if (!found) {
            error_at(C, e->span, "%lld is not a value of enum '%s'",
                     (long long)(int64_t)e->cv.bits, to->name);
            return set_type(e, err_ty(C));
        }
    }
    /* The operand is never evaluated, but keep it fully typed. */
    if (ec_ty_is_untyped(x->type)) {
        ec_Const keep = e->cv;
        e->type = to;
        default_type(C, &e->u.cast.x);
        e->cv = keep;
    }
    return set_type(e, to);
}

static ec_Type *check_cond(Checker *C, ec_Expr *e) {
    ec_Type *at, *bt, *t;
    check_expr_to(C, &e->u.cond.c, ty(C, TY_BOOL), "as the condition of '?:'");
    at = check_expr(C, &e->u.cond.a);
    bt = check_expr(C, &e->u.cond.b);
    if (is_err(at) || is_err(bt) || is_err(e->u.cond.c->type)) return set_type(e, err_ty(C));
    if (ec_ty_equal(at, bt)) {
        t = at;
    } else {
        t = unify(C, e, &e->u.cond.a, &e->u.cond.b, TK_QUESTION);
        if (is_err(t)) return set_type(e, t);
    }
    if (ec_ty_is_untyped(t)) {
        default_type(C, &e->u.cond.a);
        default_type(C, &e->u.cond.b);
        t = e->u.cond.a->type;
        if (!ec_ty_equal(t, e->u.cond.b->type)) {
            t = unify(C, e, &e->u.cond.a, &e->u.cond.b, TK_QUESTION);
        }
    }
    if (t->kind == TY_VOID) {
        error_at(C, e->span, "'?:' branches cannot be void");
        return set_type(e, err_ty(C));
    }
    {
        int c = const_bool(e->u.cond.c);
        if (c >= 0) {
            ec_Expr *pick = c ? e->u.cond.a : e->u.cond.b;
            if (pick->cv.kind != CV_NONE) e->cv = pick->cv;
        }
    }
    return set_type(e, t);
}

static ec_Type *check_assign(Checker *C, ec_Expr *e) {
    ec_TokKind op = e->u.assign.op;
    ec_Type *lt = check_expr(C, &e->u.assign.lhs);
    ec_Type *rt;
    if (is_err(lt)) {
        if (e->u.assign.rhs->kind != E_INITLIST) check_expr(C, &e->u.assign.rhs);
        return set_type(e, err_ty(C));
    }
    if (!check_assignable(C, e->u.assign.lhs, "assign to")) {
        if (e->u.assign.rhs->kind != E_INITLIST) check_expr(C, &e->u.assign.rhs);
        return set_type(e, err_ty(C));
    }
    e->u.assign.optype = lt;
    if (op == TK_ASSIGN) {
        check_expr_to(C, &e->u.assign.rhs, lt, "in assignment");
        return set_type(e, lt);
    }
    rt = check_expr(C, &e->u.assign.rhs);
    if (is_err(rt)) return set_type(e, err_ty(C));
    {
        ec_TokKind bop;
        switch (op) {
        case TK_PLUS_ASSIGN: bop = TK_PLUS; break;
        case TK_MINUS_ASSIGN: bop = TK_MINUS; break;
        case TK_STAR_ASSIGN: bop = TK_STAR; break;
        case TK_SLASH_ASSIGN: bop = TK_SLASH; break;
        case TK_PERCENT_ASSIGN: bop = TK_PERCENT; break;
        case TK_AMP_ASSIGN: bop = TK_AMP; break;
        case TK_PIPE_ASSIGN: bop = TK_PIPE; break;
        case TK_CARET_ASSIGN: bop = TK_CARET; break;
        case TK_SHL_ASSIGN: bop = TK_SHL; break;
        default: bop = TK_SHR; break;
        }
        if (!op_allowed(bop, lt)) {
            report_bad_operands(C, e, bop, lt);
            return set_type(e, err_ty(C));
        }
        if (bop == TK_SHL || bop == TK_SHR) {
            default_type(C, &e->u.assign.rhs);
            if (!ec_ty_is_int(e->u.assign.rhs->type)) {
                TN n = tname(e->u.assign.rhs->type);
                error_at(C, e->u.assign.rhs->span, "shift count must be an integer, not '%s'",
                         n.s);
                return set_type(e, err_ty(C));
            }
        } else {
            char ctx[48];
            snprintf(ctx, sizeof ctx, "in '%s'", op_name(op));
            if (!coerce(C, &e->u.assign.rhs, lt, ctx)) return set_type(e, err_ty(C));
        }
    }
    return set_type(e, lt);
}

/* Is t plain data (spec 3.8)? Reports an error naming `what` if not. */
static int need_plain(Checker *C, ec_Type *t, ec_Span sp, const char *what) {
    if (t->kind == TY_STRUCT) resolve_struct(C, t);
    if (!t->plain || t->kind == TY_VOID) {
        TN n = tname(t);
        error_at(C, sp, "%s needs a plain-data type (numbers, bool, char, enums and "
                        "structs or arrays of those), not '%s'",
                 what, n.s);
        return 0;
    }
    return 1;
}

static ec_Type *check_sizeof(Checker *C, ec_Expr *e) {
    ec_Type *t = resolve_te(C, e->u.size_of.te);
    uint64_t size, align;
    if (!t) {
        error_at(C, e->span, "sizeof needs a type, not 'auto'");
        return set_type(e, err_ty(C));
    }
    if (is_err(t)) return set_type(e, t);
    if (!need_plain(C, t, e->span, "sizeof")) return set_type(e, err_ty(C));
    ec_ty_c_layout(t, &size, &align);
    set_int_const(e, size);
    return set_type(e, ty(C, TY_UNTYPED_INT));
}

static ec_Type *check_new(Checker *C, ec_Expr *e) {
    ec_Type *t = resolve_te(C, e->u.new_.te);
    if (e->u.new_.arena) {
        if (!check_expr_to(C, &e->u.new_.arena, ptr_to(C, C->arena_ty, 0),
                           "as the arena of 'new'"))
            return set_type(e, err_ty(C));
    }
    if (!t) {
        error_at(C, e->span, "'new' needs a type, not 'auto'");
        return set_type(e, err_ty(C));
    }
    if (e->u.new_.count) {
        if (!check_index_arg(C, &e->u.new_.count, "the element count")) return set_type(e, err_ty(C));
        if (e->u.new_.count->cv.kind == CV_INT && ec_ty_is_signed(e->u.new_.count->type) &&
            (int64_t)e->u.new_.count->cv.bits < 0) {
            error_at(C, e->u.new_.count->span, "element count %lld is negative",
                     (long long)(int64_t)e->u.new_.count->cv.bits);
            return set_type(e, err_ty(C));
        }
    }
    if (is_err(t)) return set_type(e, t);
    if (t->kind == TY_VOID) {
        error_at(C, e->span, "cannot allocate 'void'");
        return set_type(e, err_ty(C));
    }
    if (is_array_like(t)) {
        TN n = tname(t);
        error_at(C, e->span, "cannot allocate an array type ('%s') with new; use new T[n], which "
                             "returns a slice",
                 n.s);
        return set_type(e, err_ty(C));
    }
    ensure_layout(C, t);
    if (t->kind == TY_STRUCT && t->state != 2) return set_type(e, err_ty(C));
    if (e->u.new_.has_init && !check_init(C, &e->u.new_.init, t, e->span))
        return set_type(e, err_ty(C));
    if (e->u.new_.count) return set_type(e, slice_of(C, t, 0));
    return set_type(e, ptr_to(C, t, 0));
}

static ec_Type *check_expr_inner(Checker *C, ec_Expr *e) {
    switch (e->kind) {
    case E_INT:
        memset(&e->cv, 0, sizeof e->cv);
        e->cv.kind = CV_INT;
        e->cv.bits = e->u.ilit.value;
        e->cv.big = e->u.ilit.value > (uint64_t)INT64_MAX;
        return set_type(e, ty(C, TY_UNTYPED_INT));
    case E_FLOAT:
        memset(&e->cv, 0, sizeof e->cv);
        e->cv.kind = CV_FLOAT;
        e->cv.f = e->u.flit.value;
        return set_type(e, ty(C, TY_UNTYPED_FLOAT));
    case E_CHAR:
        memset(&e->cv, 0, sizeof e->cv);
        e->cv.kind = CV_CHAR;
        e->cv.bits = e->u.clit.value;
        return set_type(e, ty(C, TY_CHAR));
    case E_STRING:
        memset(&e->cv, 0, sizeof e->cv);
        e->cv.kind = CV_STR;
        e->cv.s = e->u.slit.s;
        e->cv.slen = e->u.slit.len;
        return set_type(e, ty(C, TY_STRING));
    case E_BOOL:
        memset(&e->cv, 0, sizeof e->cv);
        e->cv.kind = CV_BOOL;
        e->cv.bits = (uint64_t)e->u.blit.value;
        return set_type(e, ty(C, TY_BOOL));
    case E_NULL:
        return set_type(e, ty(C, TY_NULL));
    case E_IDENT: return check_ident(C, e);
    case E_UNARY: return check_unary(C, e);
    case E_INCDEC: {
        ec_Type *t = check_expr(C, &e->u.incdec.x);
        const char *what = e->u.incdec.op == TK_INC ? "increment" : "decrement";
        if (is_err(t)) return set_type(e, t);
        if (!ec_ty_is_numeric(t)) {
            TN n = tname(t);
            error_at(C, e->span, "cannot %s a value of type '%s'%s", what, n.s,
                     t->kind == TY_PTR ? " (pointer arithmetic is not supported)" : "");
            return set_type(e, err_ty(C));
        }
        if (!check_assignable(C, e->u.incdec.x, what)) return set_type(e, err_ty(C));
        return set_type(e, t);
    }
    case E_BINARY: return check_binary(C, e);
    case E_ASSIGN: return check_assign(C, e);
    case E_COND: return check_cond(C, e);
    case E_CALL: return check_call(C, e);
    case E_MEMBER: return check_member(C, e);
    case E_INDEX: return check_index(C, e);
    case E_SLICE: return check_slice(C, e);
    case E_CAST: return check_cast(C, e);
    case E_COMPOUND: {
        ec_Type *t = resolve_te(C, e->u.compound.te);
        if (!t) {
            error_at(C, e->span, "compound literals need a type, not 'auto'");
            return set_type(e, err_ty(C));
        }
        if (is_err(t)) return set_type(e, t);
        if (!check_init(C, &e->u.compound.init, t, e->span)) return set_type(e, err_ty(C));
        return set_type(e, t);
    }
    case E_INITLIST:
        error_at(C, e->span, "this initializer list has no type here; write it as "
                             "TypeName{...}");
        return set_type(e, err_ty(C));
    case E_SIZEOF: return check_sizeof(C, e);
    case E_NEW: return check_new(C, e);
    case E_DEFAULT: return check_default(C, e);
    case E_CONV:
        return e->type;
    }
    return set_type(e, err_ty(C));
}

static ec_Type *check_expr(Checker *C, ec_Expr **ep) {
    ec_Expr *e = *ep;
    if (!e) return err_ty(C);
    if (e->type) return e->type; /* already checked (e.g. hoisted) */
    return check_expr_inner(C, e);
}

/* Check an expression whose type must be `to` (initializers, arguments, ...).
 * Brace initializer lists take their type from `to`. */
static int check_expr_to(Checker *C, ec_Expr **ep, ec_Type *to, const char *ctx) {
    ec_Expr *e = *ep;
    if (!e) return 0;
    if (e->kind == E_INITLIST) {
        if (is_err(to)) return 0;
        if (!check_init(C, &e->u.initlist, to, e->span)) {
            e->type = err_ty(C);
            return 0;
        }
        e->type = to;
        return 1;
    }
    if (is_err(check_expr(C, ep))) return 0;
    return coerce(C, ep, to, ctx);
}

static int check_init(Checker *C, ec_InitList *il, ec_Type *t, ec_Span sp) {
    size_t i;
    int ok = 1;
    if (t->kind == TY_STRUCT) {
        unsigned char *seen;
        size_t next = 0;
        resolve_struct(C, t);
        seen = (unsigned char *)alloc(C, t->nfields + 1);
        if (!seen) return 0;
        for (i = 0; i < il->count; i++) {
            ec_InitItem *it = &il->items[i];
            size_t fi;
            char ctx[96];
            if (it->desig == DESIG_INDEX) {
                error_at(C, it->desig_span, "'[index] =' designators are for arrays; use "
                                            "'.member =' in a struct initializer");
                ok = 0;
                continue;
            }
            if (it->desig == DESIG_FIELD) {
                for (fi = 0; fi < t->nfields; fi++)
                    if (t->fields[fi].name == it->field) break;
                if (fi == t->nfields) {
                    const char *sug = suggest_field(t, it->field);
                    if (sug)
                        error_at(C, it->desig_span,
                                 "struct '%s' has no member named '%s'; did you mean '%s'?",
                                 t->name, it->field, sug);
                    else
                        error_at(C, it->desig_span, "struct '%s' has no member named '%s'",
                                 t->name, it->field);
                    ok = 0;
                    continue;
                }
            } else {
                fi = next;
                if (fi >= t->nfields) {
                    error_at(C, it->value->span, "too many initializers for struct '%s'",
                             t->name);
                    ok = 0;
                    break;
                }
            }
            if (seen[fi]) {
                error_at(C, it->desig ? it->desig_span : it->value->span,
                         "member '%s' is initialized more than once", t->fields[fi].name);
                ok = 0;
            }
            seen[fi] = 1;
            next = fi + 1;
            it->slot = (int64_t)fi;
            snprintf(ctx, sizeof ctx, "for member '%s'", t->fields[fi].name);
            ok &= check_expr_to(C, &it->value, t->fields[fi].type, ctx);
        }
        return ok;
    }
    if (t->kind == TY_ARRAY || t->kind == TY_DYNARRAY || t->kind == TY_SLICE) {
        int64_t next = 0;
        for (i = 0; i < il->count; i++) {
            ec_InitItem *it = &il->items[i];
            int64_t idx = next;
            if (it->desig == DESIG_FIELD) {
                error_at(C, it->desig_span, "'.member =' designators are for structs");
                ok = 0;
                continue;
            }
            if (it->desig == DESIG_INDEX) {
                if (t->kind != TY_ARRAY) {
                    error_at(C, it->desig_span, "%s initializers cannot use '[index] =' "
                                                "designators",
                             t->kind == TY_SLICE ? "slice" : "dynamic array");
                    ok = 0;
                    continue;
                }
                if (!const_int_expr(C, &it->index, "array designator", &idx)) {
                    ok = 0;
                    continue;
                }
            }
            if (t->kind == TY_ARRAY && (idx < 0 || idx >= (int64_t)t->len)) {
                TN n = tname(t);
                if (it->desig == DESIG_INDEX)
                    error_at(C, it->desig_span, "index %lld is out of range for '%s'",
                             (long long)idx, n.s);
                else
                    error_at(C, it->value->span, "too many initializers for '%s'", n.s);
                ok = 0;
                break;
            }
            it->slot = idx;
            next = idx + 1;
            ok &= check_expr_to(C, &it->value, t->elem, "in array initializer");
        }
        return ok;
    }
    if (t->kind == TY_MAP) {
        error_at(C, sp, "a map cannot be initialized with a brace list; add entries with "
                        "m[key] = value");
        return 0;
    }
    {
        TN n = tname(t);
        if (il->count == 1 && il->items[0].desig == DESIG_NONE)
            error_at(C, sp, "braces are not needed around an initializer for '%s'", n.s);
        else
            error_at(C, sp, "cannot initialize a value of type '%s' with a brace list", n.s);
    }
    return 0;
}

/* ---- statements -------------------------------------------------------------------------- */

static void check_stmt(Checker *C, ec_Stmt *s);
static void push_block(Checker *C, const void *id, const ec_Stmt *braced, ec_Stmt **items,
                       size_t n);
static void pop_block(Checker *C);
static const ec_Stmt *cur_braced(const Checker *C);
static void set_item(Checker *C, size_t i);
static void check_body(Checker *C, ec_Stmt *body);

static void check_condition(Checker *C, ec_Expr **ep, const char *what) {
    ec_Expr *e = *ep;
    char ctx[64];
    if (!e) return;
    if (e->kind == E_ASSIGN && e->u.assign.op == TK_ASSIGN) {
        check_expr(C, ep);
        error_at(C, e->span, "assignment cannot be used as a condition; did you mean '=='?");
        return;
    }
    snprintf(ctx, sizeof ctx, "as the condition of '%s'", what);
    check_expr_to(C, ep, ty(C, TY_BOOL), ctx);
}

/* Shared by local and global variable declarations. */
static void check_var_init(Checker *C, ec_VarDecl *v, ec_Sym *s) {
    ec_Type *t = resolve_te(C, v->te);
    if (!t) { /* auto */
        if (!v->init) {
            error_at(C, v->name_span, "'auto' variable '%s' needs an initializer", v->name);
            t = err_ty(C);
        } else if (v->init->kind == E_INITLIST) {
            error_at(C, v->init->span, "cannot infer a type from an initializer list; write the "
                                       "type explicitly");
            t = err_ty(C);
        } else {
            check_expr(C, &v->init);
            default_type(C, &v->init);
            t = v->init->type;
            if (t->kind == TY_VOID) {
                error_at(C, v->init->span, "cannot declare a variable from a void expression");
                t = err_ty(C);
            } else if (t->kind == TY_NULL) {
                error_at(C, v->init->span, "cannot infer a type from NULL; write the pointer type");
                t = err_ty(C);
            }
        }
        s->type = t;
    } else {
        s->type = t;
        if (t->kind == TY_VOID) {
            error_at(C, v->te->span, "variable '%s' cannot have type 'void'", v->name);
            s->type = t = err_ty(C);
        }
        if (v->init) {
            char ctx[96];
            snprintf(ctx, sizeof ctx, "in the initialization of '%s'", v->name);
            check_expr_to(C, &v->init, t, ctx);
        }
    }
    if (te_var_const(v->te)) {
        s->is_const = 1;
        if (!v->init) error_at(C, v->name_span, "constant '%s' needs an initializer", v->name);
        if (t->kind == TY_DYNARRAY || t->kind == TY_MAP) {
            error_at(C, v->te->span, "const %s are not supported yet",
                     t->kind == TY_MAP ? "maps" : "dynamic arrays");
        }
        if (v->init && v->init->cv.kind != CV_NONE && is_scalar(t)) s->cv = v->init->cv;
    }
}

static void check_local_decls(Checker *C, ec_Stmt *s) {
    size_t i;
    for (i = 0; i < s->u.decls.count; i++) {
        ec_VarDecl *v = &s->u.decls.items[i];
        ec_Sym *sym = new_sym(C, SYM_VAR, v->name, v->name_span);
        if (!sym) return;
        v->sym = sym;
        check_var_init(C, v, sym);
        declare_local(C, sym);
    }
}

static Target *find_target(Checker *C, const char *label, int want_loop) {
    size_t i = C->targets.count;
    while (i-- > 0) {
        Target *t = &C->targets.items[i];
        if (label ? t->label == label : (!want_loop || t->is_loop)) return t;
    }
    return NULL;
}

static void push_target(Checker *C, ec_Stmt *s, int is_loop) {
    Target t;
    t.stmt = s;
    t.label = s->label;
    t.is_loop = is_loop;
    EC_VEC_PUSH(C->A, &C->targets, t, &C->vec_err);
}

static void pop_target(Checker *C) {
    if (C->targets.count) C->targets.count--;
}

/* Does control never fall off the end of `s`? */
static int no_fallthrough(const ec_Stmt *s) {
    size_t i;
    if (!s) return 0;
    switch (s->kind) {
    case S_RETURN: case S_BREAK: case S_CONTINUE: case S_THROW: case S_GOTO: return 1;
    case S_BLOCK: {
        /* A label after a jump makes the rest reachable again. */
        int r = 0;
        for (i = 0; i < s->u.block.count; i++) {
            if (s->u.block.items[i]->label) r = 0;
            if (no_fallthrough(s->u.block.items[i])) r = 1;
        }
        return r;
    }
    case S_TRY:
        return no_fallthrough(s->u.try_.body) && no_fallthrough(s->u.try_.handler);
    case S_IF:
        return s->u.if_.else_s && no_fallthrough(s->u.if_.then_s) &&
               no_fallthrough(s->u.if_.else_s);
    case S_WHILE:
        return !s->has_break && s->u.while_.cond->cv.kind == CV_BOOL && s->u.while_.cond->cv.bits;
    case S_DO:
        return !s->has_break &&
               ((s->u.while_.cond->cv.kind == CV_BOOL && s->u.while_.cond->cv.bits) ||
                no_fallthrough(s->u.while_.body));
    case S_FOR:
        return !s->has_break &&
               (!s->u.for_.cond ||
                (s->u.for_.cond->cv.kind == CV_BOOL && s->u.for_.cond->cv.bits));
    case S_SWITCH:
        /* Every clause ends in a jump (spec 7.1), so if nothing breaks out
         * of the switch and some clause always matches, control cannot
         * continue past it. */
        return !s->has_break && s->exhaustive;
    default:
        return 0;
    }
}

/* Spec 7.1: a non-empty case body must end in a jump. */
static int ends_case(const ec_Stmt *s) {
    if (!s) return 1;
    switch (s->kind) {
    case S_BREAK: case S_CONTINUE: case S_RETURN: case S_FALLTHROUGH: case S_THROW: case S_GOTO:
        return 1;
    case S_BLOCK: return s->u.block.count && ends_case(s->u.block.items[s->u.block.count - 1]);
    case S_IF: return s->u.if_.else_s && ends_case(s->u.if_.then_s) && ends_case(s->u.if_.else_s);
    default: return no_fallthrough(s);
    }
}

static void check_switch(Checker *C, ec_Stmt *s) {
    ec_Type *t = check_expr(C, &s->u.switch_.subject);
    size_t i, j, k;
    int has_default = 0;
    EC_VEC(ec_Expr *) seen = {NULL, 0, 0};

    if (!is_err(t)) {
        default_type(C, &s->u.switch_.subject);
        t = s->u.switch_.subject->type;
        if (!(ec_ty_is_int(t) || t->kind == TY_CHAR || t->kind == TY_ENUM ||
              t->kind == TY_STRING)) {
            TN n = tname(t);
            error_at(C, s->u.switch_.subject->span,
                     "switch needs an integer, char, enum or string value, not '%s'", n.s);
            t = err_ty(C);
        }
    }
    push_target(C, s, 0);
    for (i = 0; i < s->u.switch_.nclauses; i++) {
        ec_SwitchClause *c = &s->u.switch_.clauses[i];
        if (c->is_default) {
            if (has_default) error_at(C, c->span, "switch has more than one 'default' label");
            has_default = 1;
        }
        for (j = 0; j < c->nlabels; j++) {
            ec_Expr **lp = &c->labels[j];
            if (is_err(t)) {
                check_expr(C, lp);
                continue;
            }
            if (!check_expr_to(C, lp, t, "as a case label")) continue;
            if ((*lp)->cv.kind == CV_NONE) {
                error_at(C, (*lp)->span, "case labels must be constants");
                continue;
            }
            for (k = 0; k < seen.count; k++) {
                const ec_Const *a = &seen.items[k]->cv, *b = &(*lp)->cv;
                int same = a->kind == CV_STR ? (a->slen == b->slen && memcmp(a->s, b->s, a->slen) == 0)
                                             : a->bits == b->bits;
                if (same) {
                    error_at(C, (*lp)->span, "duplicate case label");
                    note_at(C, seen.items[k]->span, "previous case label is here");
                    break;
                }
            }
            EC_VEC_PUSH(C->A, &seen, *lp, &C->vec_err);
        }
        push_scope(C);
        push_block(C, c, cur_braced(C), c->body, c->nbody);
        for (j = 0; j < c->nbody; j++) {
            ec_Stmt *b = c->body[j];
            set_item(C, j);
            if (b->kind == S_FALLTHROUGH && j + 1 != c->nbody) {
                error_at(C, b->span, "'fallthrough' must be the last statement of a case");
            }
            if (b->kind == S_FALLTHROUGH && j + 1 == c->nbody && i + 1 == s->u.switch_.nclauses) {
                error_at(C, b->span, "'fallthrough' in the last case of a switch");
            }
            if (b->kind != S_FALLTHROUGH) check_stmt(C, b);
        }
        pop_block(C);
        pop_scope(C);
        if (c->nbody && !ends_case(c->body[c->nbody - 1])) {
            error_at(C, c->body[c->nbody - 1]->span,
                     "case body must end with 'break', 'fallthrough', 'return', 'continue', "
                     "'throw' or 'goto' (EasyC does not fall through implicitly)");
        }
        if (c->nbody == 0) {
            error_at(C, c->span, "case has no statements (stacked labels must be followed by a "
                                 "body)");
        }
    }
    pop_target(C);
    s->exhaustive = has_default;

    /* Enum switches without default must cover every member. */
    if (!is_err(t) && t->kind == TY_ENUM && !has_default) {
        char missing[256];
        size_t mlen = 0, nmissing = 0;
        missing[0] = '\0';
        resolve_enum(C, t);
        for (i = 0; i < t->nmembers; i++) {
            int covered = 0;
            for (k = 0; k < seen.count; k++)
                if (seen.items[k]->cv.bits == t->members[i]->cv.bits) covered = 1;
            if (!covered) {
                nmissing++;
                if (mlen + strlen(t->members[i]->name) + 4 < sizeof missing) {
                    mlen += (size_t)snprintf(missing + mlen, sizeof missing - mlen, "%s%s",
                                             mlen ? ", " : "", t->members[i]->name);
                }
            }
        }
        if (!nmissing) s->exhaustive = 1;
        if (nmissing) {
            error_at(C, s->u.switch_.subject->span,
                     "switch on enum '%s' does not handle %s (add the missing cases or a "
                     "'default')",
                     t->name, missing);
        }
    }
    EC_VEC_FREE(C->A, &seen);
}

static void check_foreach(Checker *C, ec_Stmt *s) {
    ec_VarDecl *v = &s->u.foreach.var;
    ec_Type *it = check_expr(C, &s->u.foreach.iter);
    ec_Type *elem = err_ty(C), *vt;
    ec_Sym *sym;

    if (!is_err(it)) {
        if (it->kind == TY_ARRAY || it->kind == TY_DYNARRAY || it->kind == TY_SLICE) elem = it->elem;
        else if (it->kind == TY_STRING) elem = ty(C, TY_CHAR);
        else if (it->kind == TY_BYTES) elem = ty(C, TY_U8);
        else if (it->kind == TY_MAP) elem = it->key;
        else {
            TN n = tname(it);
            error_at(C, s->u.foreach.iter->span,
                     "cannot iterate over '%s' (for-each needs an array, a dynamic array, a "
                     "map, a string or Bytes)",
                     n.s);
        }
    }
    vt = resolve_te(C, v->te);
    if (!vt) vt = elem;
    else if (!is_err(elem) && !is_err(vt) && !implicit_ok(elem, vt)) {
        TN a = tname(elem), b = tname(vt);
        error_at(C, v->te->span, "loop variable has type '%s' but the %s are '%s'%s", b.s,
                 it->kind == TY_MAP ? "keys" : "elements", a.s,
                 it->kind == TY_STRING ? " (iterating a string yields chars)" : "");
        vt = err_ty(C);
    }
    sym = new_sym(C, SYM_VAR, v->name, v->name_span);
    if (!sym) return;
    sym->type = vt;
    sym->is_const = te_var_const(v->te);
    v->sym = sym;
    push_scope(C);
    declare_local(C, sym);
    push_target(C, s, 1);
    check_body(C, s->u.foreach.body);
    pop_target(C);
    pop_scope(C);
}

/* ---- goto support ----------------------------------------------------------------------- */

static void push_block(Checker *C, const void *id, const ec_Stmt *braced, ec_Stmt **items,
                       size_t n) {
    BlockEnt b;
    b.id = id;
    b.braced = braced;
    b.items = items;
    b.nitems = n;
    b.item = 0;
    EC_VEC_PUSH(C->A, &C->blocks, b, &C->vec_err);
}

static void pop_block(Checker *C) {
    if (C->blocks.count) C->blocks.count--;
}

static const ec_Stmt *cur_braced(const Checker *C) {
    return C->blocks.count ? C->blocks.items[C->blocks.count - 1].braced : NULL;
}

static void set_item(Checker *C, size_t i) {
    if (C->blocks.count) C->blocks.items[C->blocks.count - 1].item = i;
}

/* Snapshot the block chain for a goto or a label. */
static void record_jump(Checker *C, ec_Stmt *s, int is_label) {
    JumpRec r;
    size_t i, n = C->blocks.count;
    r.stmt = s;
    r.depth = n;
    r.ids = (const void **)alloc(C, (n + 1) * sizeof *r.ids);
    r.idx = (size_t *)alloc(C, (n + 1) * sizeof *r.idx);
    r.ents = is_label ? (BlockEnt *)alloc(C, (n + 1) * sizeof *r.ents) : NULL;
    if (!r.ids || !r.idx || (is_label && !r.ents)) return;
    for (i = 0; i < n; i++) {
        r.ids[i] = C->blocks.items[i].id;
        r.idx[i] = C->blocks.items[i].item;
        if (r.ents) r.ents[i] = C->blocks.items[i];
    }
    if (is_label) {
        size_t k;
        for (k = 0; k < C->labels.count; k++) {
            if (C->labels.items[k].stmt->label == s->label) {
                error_at(C, s->label_span, "duplicate label '%s'", s->label);
                note_at(C, C->labels.items[k].stmt->label_span, "'%s' was first used here",
                        s->label);
                return;
            }
        }
        /* The label's defer scope is its nearest braced block; count the
         * defers that precede the label there. */
        s->label_block = cur_braced(C);
        s->label_defers = 0;
        for (i = n; i-- > 0;) {
            if (r.ents[i].id == s->label_block) {
                size_t j;
                for (j = 0; j < r.idx[i] && j < r.ents[i].nitems; j++)
                    if (r.ents[i].items[j]->kind == S_DEFER) s->label_defers++;
                break;
            }
        }
        EC_VEC_PUSH(C->A, &C->labels, r, &C->vec_err);
    } else {
        EC_VEC_PUSH(C->A, &C->gotos, r, &C->vec_err);
    }
}

/* Spec 7.2: a goto stays in its function, never jumps into a block, and
 * never jumps forward over a declaration or a defer in the label's block. */
static void resolve_gotos(Checker *C) {
    size_t g, k, lev, j;
    for (g = 0; g < C->gotos.count; g++) {
        JumpRec *gr = &C->gotos.items[g];
        ec_Stmt *gs = gr->stmt;
        JumpRec *lr = NULL;
        for (k = 0; k < C->labels.count; k++)
            if (C->labels.items[k].stmt->label == gs->u.jump.label) lr = &C->labels.items[k];
        if (!lr) {
            error_at(C, gs->u.jump.label_span, "no label '%s' in this function",
                     gs->u.jump.label);
            continue;
        }
        if (lr->depth > gr->depth) goto into_block;
        for (lev = 0; lev < lr->depth; lev++)
            if (lr->ids[lev] != gr->ids[lev]) goto into_block;
        lev = lr->depth - 1;
        if (lr->idx[lev] > gr->idx[lev]) {
            const BlockEnt *b = &lr->ents[lev];
            for (j = gr->idx[lev] + 1; j < lr->idx[lev] && b->items; j++) {
                const ec_Stmt *it = b->items[j];
                if (it->kind == S_DECLS && it->u.decls.count) {
                    error_at(C, gs->span, "goto '%s' jumps over the declaration of '%s'",
                             gs->u.jump.label, it->u.decls.items[0].name);
                    note_at(C, it->u.decls.items[0].name_span, "'%s' is declared here",
                            it->u.decls.items[0].name);
                    goto next;
                }
                if (it->kind == S_DEFER) {
                    error_at(C, gs->span, "goto '%s' jumps over a defer statement",
                             gs->u.jump.label);
                    note_at(C, it->span, "the defer is here");
                    goto next;
                }
            }
        }
        gs->u.jump.target = lr->stmt;
        continue;
    into_block:
        error_at(C, gs->span, "goto '%s' jumps into a block (it may only jump to labels in the "
                              "same or an enclosing block)",
                 gs->u.jump.label);
        note_at(C, lr->stmt->label_span, "label '%s' is here", gs->u.jump.label);
    next:;
    }
}

/* Body of if/loops/defer: unbraced bodies get their own goto block. */
static void check_body(Checker *C, ec_Stmt *body) {
    if (!body) return;
    if (body->kind == S_BLOCK) {
        check_stmt(C, body);
        return;
    }
    push_block(C, body, cur_braced(C), NULL, 1);
    check_stmt(C, body);
    pop_block(C);
}

static void check_block_items(Checker *C, ec_Stmt *blk) {
    size_t i;
    push_block(C, blk, blk, blk->u.block.items, blk->u.block.count);
    for (i = 0; i < blk->u.block.count; i++) {
        set_item(C, i);
        C->direct_in_block = 1;
        check_stmt(C, blk->u.block.items[i]);
    }
    pop_block(C);
}

static void check_stmt(Checker *C, ec_Stmt *s) {
    int direct = C->direct_in_block;
    C->direct_in_block = 0;
    if (!s) return;
    if (s->label) record_jump(C, s, 1);
    switch (s->kind) {
    case S_EMPTY:
    case S_FALLTHROUGH:
        if (s->kind == S_FALLTHROUGH)
            error_at(C, s->span, "'fallthrough' can only be used at the end of a case");
        return;
    case S_BLOCK:
        push_scope(C);
        check_block_items(C, s);
        pop_scope(C);
        return;
    case S_DECLS:
        check_local_decls(C, s);
        return;
    case S_DEFER: {
        size_t saved = C->defer_targets;
        const BlockEnt *b = C->blocks.count ? &C->blocks.items[C->blocks.count - 1] : NULL;
        if (!direct || !b || b->id != b->braced) {
            error_at(C, s->span, "defer must be a statement directly inside a { } block%s",
                     b && b->id != b->braced && b->items ? " (wrap the case body in braces)" : "");
        }
        C->defer_depth++;
        C->defer_targets = C->targets.count;
        push_scope(C);
        check_body(C, s->u.defer.body);
        pop_scope(C);
        C->defer_depth--;
        C->defer_targets = saved;
        return;
    }
    case S_TRY: {
        ec_VarDecl *v = &s->u.try_.var;
        ec_Type *t;
        ec_Sym *sym;
        check_stmt(C, s->u.try_.body);
        t = resolve_te(C, v->te);
        if (t && !is_err(t) && !ec_ty_equal(t, C->error_ty)) {
            TN n = tname(t);
            error_at(C, v->te->span, "catch must declare an 'error' variable, e.g. catch (error "
                                     "e), not '%s'",
                     n.s);
            t = err_ty(C);
        }
        if (!t) {
            error_at(C, v->te->span, "catch must declare an 'error' variable, e.g. catch (error "
                                     "e)");
            t = err_ty(C);
        }
        sym = new_sym(C, SYM_VAR, v->name, v->name_span);
        if (!sym) return;
        sym->type = t;
        sym->is_const = te_var_const(v->te);
        v->sym = sym;
        push_scope(C);
        declare_local(C, sym);
        check_stmt(C, s->u.try_.handler);
        pop_scope(C);
        return;
    }
    case S_THROW:
        check_expr_to(C, &s->u.throw_.value, C->error_ty, "in throw statement");
        return;
    case S_GOTO:
        if (C->top_stmt) {
            error_at(C, s->span, "goto cannot be used in top-level code");
            return;
        }
        if (C->defer_depth) {
            error_at(C, s->span, "goto cannot be used inside a defer");
            return;
        }
        record_jump(C, s, 0);
        return;
    case S_EXPR:
        check_expr(C, &s->u.expr.e);
        default_type(C, &s->u.expr.e);
        return;
    case S_IF:
        check_condition(C, &s->u.if_.cond, "if");
        push_scope(C);
        check_body(C, s->u.if_.then_s);
        pop_scope(C);
        push_scope(C);
        check_body(C, s->u.if_.else_s);
        pop_scope(C);
        return;
    case S_WHILE: case S_DO:
        if (s->kind == S_WHILE) check_condition(C, &s->u.while_.cond, "while");
        push_target(C, s, 1);
        push_scope(C);
        check_body(C, s->u.while_.body);
        pop_scope(C);
        pop_target(C);
        if (s->kind == S_DO) check_condition(C, &s->u.while_.cond, "do-while");
        return;
    case S_FOR:
        push_scope(C);
        if (s->u.for_.init) check_stmt(C, s->u.for_.init);
        if (s->u.for_.cond) check_condition(C, &s->u.for_.cond, "for");
        if (s->u.for_.step) {
            check_expr(C, &s->u.for_.step);
            default_type(C, &s->u.for_.step);
        }
        push_target(C, s, 1);
        push_scope(C);
        check_body(C, s->u.for_.body);
        pop_scope(C);
        pop_target(C);
        pop_scope(C);
        return;
    case S_FOREACH:
        check_foreach(C, s);
        return;
    case S_SWITCH:
        check_switch(C, s);
        return;
    case S_BREAK: case S_CONTINUE: {
        int is_break = s->kind == S_BREAK;
        Target *t = find_target(C, s->u.jump.label, !is_break);
        if (!t) {
            if (s->u.jump.label)
                error_at(C, s->u.jump.label_span, "no enclosing loop or switch is labeled '%s'",
                         s->u.jump.label);
            else if (is_break)
                error_at(C, s->span, "'break' outside of a loop or switch");
            else
                error_at(C, s->span, "'continue' outside of a loop");
            return;
        }
        if (!is_break && !t->is_loop) {
            error_at(C, s->u.jump.label_span, "'continue %s' must name a loop, not a switch",
                     s->u.jump.label);
            return;
        }
        if (C->defer_depth && (size_t)(t - C->targets.items) < C->defer_targets) {
            error_at(C, s->span, "cannot %s out of a defer", is_break ? "break" : "continue");
            return;
        }
        if (is_break) t->stmt->has_break = 1;
        s->u.jump.target = t->stmt;
        return;
    }
    case S_RETURN:
        if (C->top_stmt && !C->cur_ret) {
            error_at(C, s->span, "return cannot be used in top-level code");
            return;
        }
        if (!C->cur_ret) return;
        if (C->defer_depth) {
            error_at(C, s->span, "cannot return from inside a defer");
            return;
        }
        if (C->cur_ret->kind == TY_VOID) {
            if (s->u.ret.value) {
                check_expr(C, &s->u.ret.value);
                error_at(C, s->u.ret.value->span, "void function '%s' cannot return a value",
                         C->cur_func->name);
            }
        } else if (!s->u.ret.value) {
            TN n = tname(C->cur_ret);
            error_at(C, s->span, "function '%s' must return a value of type '%s'",
                     C->cur_func->name, n.s);
        } else {
            check_expr_to(C, &s->u.ret.value, C->cur_ret, "in return statement");
        }
        return;
    }
}

/* ---- declarations ---------------------------------------------------------------------------- */

/* Language built-ins are reserved; library functions and constants may be
 * hidden by a program's own globals. */
static int reserved_builtin(const ec_Sym *b) {
    if (b->kind == SYM_TYPE) return 1;
    if (b->kind != SYM_BUILTIN) return 0;
    switch (b->builtin) {
    case BI_NATIVE: case BI_ABS: case BI_MIN: case BI_MAX: case BI_CLAMP: return 0;
    default: return 1;
    }
}

static void declare_global(Checker *C, const char *name, ec_Span sp, ec_Sym *s) {
    ec_PtrMap *scope = C->unit ? &C->unit->own : &C->host;
    ec_Sym *prev = (ec_Sym *)ec_ptrmap_get(scope, name);
    ec_Sym *b = (ec_Sym *)ec_ptrmap_get(&C->builtins, name);
    if (!prev && C->unit) prev = (ec_Sym *)ec_ptrmap_get(&C->host, name);
    s->unit = C->unit ? (int)(C->unit - C->units) : -1;
    if (b && reserved_builtin(b)) {
        error_at(C, sp, "'%s' is a built-in %s and cannot be redefined", name,
                 b->kind == SYM_TYPE ? "type" : "function");
        return;
    }
    if (prev && prev->from_host) {
        if (s->from_host)
            error_at(C, sp, "'%s' is already declared by the host application", name);
        else
            error_at(C, sp, "'%s' is provided by the host application and cannot be redefined",
                     name);
        return;
    }
    if (prev) {
        error_at(C, sp, "redefinition of '%s'", name);
        note_at(C, prev->span, "'%s' was previously declared here", name);
        return;
    }
    if (ec_ptrmap_put(scope, name, s) != 0) C->arena->oom = 1;
}

static void declare_decls(Checker *C, ec_Ast *ast) {
    size_t i, j;
    for (i = 0; i < ast->ndecls; i++) {
        ec_Decl *d = ast->decls[i];
        ec_Sym *s;
        C->file = decl_file(C, d);
        switch (d->kind) {
        case D_IMPORT:
            if (!C->unit)
                error_at(C, d->span, "host declarations cannot import files");
            else if (d->is_export)
                error_at(C, d->span, "imports cannot be exported (each file imports what it "
                                     "uses)");
            continue;
        case D_FUNC:
            s = new_sym(C, SYM_FUNC, d->name, d->name_span);
            if (s && d->is_host) s->host = d->host_index + 1;
            break;
        case D_VAR:
            s = new_sym(C, SYM_VAR, d->name, d->name_span);
            if (s) s->is_global = 1;
            break;
        case D_STRUCT: case D_ENUM: {
            ec_Type *t = make_type(C, d->kind == D_STRUCT ? TY_STRUCT : TY_ENUM);
            s = new_sym(C, SYM_TYPE, d->name, d->name_span);
            if (!t || !s) return;
            t->name = d->name;
            t->decl = d;
            t->state = 0;
            t->slots = 1;
            t->plain = 1;
            s->type = t;
            s->from_host = d->is_host;
            if (d->kind == D_STRUCT && d->u.struct_.opaque) {
                t->opaque = 1;
                t->plain = 0;
                t->state = 2;
            }
            if (d->kind == D_ENUM) {
                t->nmembers = d->u.enum_.nitems;
                if (t->nmembers == 0)
                    error_at(C, d->name_span, "enum '%s' must have at least one member", d->name);
                t->members = (ec_Sym **)alloc(C, (t->nmembers + 1) * sizeof *t->members);
                if (!t->members) return;
                for (j = 0; j < t->nmembers; j++) {
                    ec_EnumItem *it = &d->u.enum_.items[j];
                    ec_Sym *m = new_sym(C, SYM_ENUM_MEMBER, it->name, it->name_span);
                    if (!m) return;
                    m->type = t;
                    m->from_host = d->is_host;
                    m->exported = d->is_export || (C->unit && C->unit->ast->layered);
                    it->sym = m;
                    t->members[j] = m;
                    declare_global(C, it->name, it->name_span, m);
                }
            }
            break;
        }
        case D_TYPEDEF:
            s = new_sym(C, SYM_TYPE, d->name, d->name_span);
            break;
        default:
            continue;
        }
        if (!s) return;
        s->decl = d;
        s->from_host = d->is_host;
        s->exported = d->is_export || (C->unit && C->unit->ast->layered);
        d->sym = s;
        /* A struct member's body is reached as Struct.member, not by name
         * (declare_global would set its file, done here instead). */
        if (d->kind == D_FUNC && d->u.func.owner) {
            s->unit = C->unit ? (int)(C->unit - C->units) : -1;
            continue;
        }
        declare_global(C, d->name, d->name_span, s);
    }
}

/* The names a file imports: the exports of each file it imports. */
static void import_names(Checker *C, Unit *u) {
    size_t i, j, k, n = u->ast->nimports;
    for (i = 0; i < n; i++) {
        /* REPL layers: the last import's names win (they are added first) */
        size_t at = u->ast->layered ? n - 1 - i : i;
        const ec_Ast *from = u->ast->imports[at];
        const Unit *t = NULL;
        for (k = 0; k < C->nunits; k++)
            if (C->units[k].ast == from) t = &C->units[k];
        if (!t || t == u) continue;
        for (k = 0; k < n; k++)
            if (u->ast->imports[k] == from) break;
        if (k != at) continue; /* imported twice: only the first counts */
        for (j = 0; j < t->own.cap; j++) {
            ec_Sym *s = (ec_Sym *)t->own.vals[j];
            ec_Sym *prev;
            if (!t->own.keys[j] || !s->exported) continue;
            prev = (ec_Sym *)ec_ptrmap_get(&u->imported, s->name);
            if (!prev) {
                if (ec_ptrmap_put(&u->imported, s->name, s) != 0) C->arena->oom = 1;
            } else if (prev != s && !prev->ambig_a && !u->ast->layered) {
                ec_Span none;
                ec_Sym *amb;
                memset(&none, 0, sizeof none);
                amb = new_sym(C, s->kind, s->name, none);
                if (!amb) return;
                amb->ambig_a = prev;
                amb->ambig_b = s;
                if (ec_ptrmap_put(&u->imported, s->name, amb) != 0) C->arena->oom = 1;
            }
        }
    }
}

static void signature_decls(Checker *C, ec_Ast *ast) {
    size_t i, j;
    for (i = 0; i < ast->ndecls; i++) {
        ec_Decl *d = ast->decls[i];
        ec_Sym *s = d->sym;
        if (!s) continue;
        C->file = decl_file(C, d);
        switch (d->kind) {
        case D_STRUCT: resolve_struct(C, s->type); break;
        case D_ENUM: resolve_enum(C, s->type); break;
        case D_TYPEDEF: resolve_typedef(C, s); break;
        case D_FUNC: {
            ec_Type *rt = resolve_te(C, d->u.func.ret);
            if (!rt) {
                error_at(C, d->u.func.ret->span, "functions must declare their return type "
                                                 "('auto' is not allowed)");
                rt = err_ty(C);
            }
            s->type = rt;
            s->nparams = d->u.func.nparams;
            s->params = (ec_Type **)alloc(C, (s->nparams + 1) * sizeof *s->params);
            if (!s->params) return;
            for (j = 0; j < s->nparams; j++) {
                ec_Param *p = &d->u.func.params[j];
                ec_Type *pt = resolve_te(C, p->te);
                if (!pt) {
                    error_at(C, p->te->span, "parameters cannot be declared 'auto'");
                    pt = err_ty(C);
                } else if (pt->kind == TY_VOID) {
                    error_at(C, p->te->span, "parameter '%s' cannot have type 'void'", p->name);
                    pt = err_ty(C);
                }
                s->params[j] = pt;
            }
            if (strcmp(d->name, "main") == 0) {
                if (rt->kind != TY_I32 && !is_err(rt))
                    error_at(C, d->u.func.ret->span, "'main' must return 'int'");
                if (s->nparams > 1 ||
                    (s->nparams == 1 && !is_err(s->params[0]) &&
                     !(s->params[0]->kind == TY_SLICE &&
                       s->params[0]->elem->kind == TY_STRING)))
                    error_at(C, d->name_span, "'main' must be declared 'int main()' or 'int "
                                              "main(string args[])'");
            }
            break;
        }
        case D_VAR:
            /* Explicit types are known now; `auto` waits for the initializer. */
            if (d->u.var.te->base != TK_KW_AUTO && !te_var_const(d->u.var.te)) {
                ec_Type *t = resolve_te(C, d->u.var.te);
                s->type = t;
            }
            break;
        default:
            break;
        }
    }
}

static void check_function(Checker *C, ec_Decl *d) {
    ec_Sym *fs = d->sym;
    size_t i;
    if (!fs || d->is_host) return; /* native functions have no body to check */
    C->cur_func = fs;
    C->cur_ret = fs->type ? fs->type : err_ty(C);
    C->locals.count = 0;
    C->scopes.count = 0;
    C->targets.count = 0;
    push_scope(C);
    for (i = 0; i < d->u.func.nparams; i++) {
        ec_Param *p = &d->u.func.params[i];
        ec_Sym *s = new_sym(C, SYM_VAR, p->name, p->name_span);
        if (!s) return;
        s->type = fs->params[i];
        s->is_const = te_var_const(p->te);
        p->sym = s;
        declare_local(C, s);
    }
    /* The body block shares the parameter scope, like C. */
    C->blocks.count = 0;
    C->labels.count = 0;
    C->gotos.count = 0;
    C->defer_depth = 0;
    check_block_items(C, d->u.func.body);
    pop_scope(C);
    resolve_gotos(C);

    if (C->cur_ret->kind != TY_VOID && !is_err(C->cur_ret) && !no_fallthrough(d->u.func.body)) {
        ec_Span end;
        end.start = d->u.func.body->span.end;
        end.start.col = end.start.col > 1 ? end.start.col - 1 : 1;
        end.end = d->u.func.body->span.end;
        error_at(C, end, "function '%s' can reach its end without returning a value", d->name);
    }
    C->cur_func = NULL;
    C->cur_ret = NULL;
}

/* Calls fn(C, ast) for the host declarations and then each file, with the
 * matching scope current. */
static void each_ast(Checker *C, ec_Ast *host, void (*fn)(Checker *, ec_Ast *)) {
    size_t u;
    if (host) {
        C->unit = NULL;
        fn(C, host);
    }
    for (u = 0; u < C->nunits; u++) {
        C->unit = &C->units[u];
        fn(C, C->units[u].ast);
    }
    C->unit = NULL;
}

static void resolve_globals(Checker *C, ec_Ast *ast) {
    size_t i;
    for (i = 0; i < ast->ndecls; i++) {
        ec_Decl *d = ast->decls[i];
        C->file = decl_file(C, d);
        if (d->kind == D_VAR && d->sym) resolve_global(C, d->sym, d->name_span);
    }
}

/* A statement at the top level of a file (spec 5): checked in the file's
 * scope, as if it were in a function of its own with no return value. Its
 * locals (in blocks, loops, catch clauses) stay inside it. */
static void check_top_stmt(Checker *C, ec_Decl *d) {
    ec_Stmt *s = d->u.stmt;
    if (!s) return;
    if (s->kind == S_DEFER) {
        error_at(C, s->span, "defer cannot be used in top-level code; put it in a { } block or "
                             "a function");
        return;
    }
    C->cur_func = NULL;
    C->cur_ret = NULL;
    C->top_stmt = 1;
    C->top_pos = d->span.start;
    C->locals.count = 0;
    C->scopes.count = 0;
    C->targets.count = 0;
    C->blocks.count = 0;
    C->labels.count = 0;
    C->gotos.count = 0;
    C->defer_depth = 0;
    push_scope(C);
    check_stmt(C, s);
    pop_scope(C);
    C->top_stmt = 0;
}

static void check_functions(Checker *C, ec_Ast *ast) {
    size_t i;
    if (ast->reused) return; /* compiled by an earlier load: only its declarations matter */
    for (i = 0; i < ast->ndecls; i++) {
        ec_Decl *d = ast->decls[i];
        C->file = decl_file(C, d);
        if (d->kind == D_FUNC) check_function(C, d);
        else if (d->kind == D_STMT) check_top_stmt(C, d);
        else if (d->kind == D_STRUCT && d->sym && d->sym->type &&
                 d->sym->type->kind == TY_STRUCT) {
            ec_Type *t = d->sym->type;
            size_t k;
            for (k = 0; k < t->nfields; k++) resolve_default(C, t, k);
        }
    }
}

int ec_check(ec_Arena *arena, ec_Interns *interns, ec_DiagList *diags, ec_Ast *host,
             ec_Ast **files, size_t nfiles) {
    Checker C;
    size_t i;
    const char *first = nfiles ? files[0]->file : host ? host->file : "<input>";

    memset(&C, 0, sizeof C);
    C.arena = arena;
    C.A = arena->A;
    C.in = interns;
    C.diags = diags;
    C.file = first;
    if (!init_builtin_types(&C)) return -1;
    ec_ptrmap_init(&C.host, C.A);
    ec_ptrmap_init(&C.builtins, C.A);
    if (nfiles) {
        C.units = (Unit *)alloc(&C, nfiles * sizeof *C.units);
        if (!C.units) {
            ec_ptrmap_free(&C.host);
            ec_ptrmap_free(&C.builtins);
            return -1;
        }
        C.nunits = nfiles;
        for (i = 0; i < nfiles; i++) {
            C.units[i].ast = files[i];
            ec_ptrmap_init(&C.units[i].own, C.A);
            ec_ptrmap_init(&C.units[i].imported, C.A);
        }
    }

    declare_builtins(&C);
    each_ast(&C, host, declare_decls);
    for (i = 0; i < C.nunits; i++) import_names(&C, &C.units[i]);
    each_ast(&C, host, signature_decls);
    each_ast(&C, host, resolve_globals);
    each_ast(&C, host, check_functions);
    C.file = first;

    if (C.vec_err) arena->oom = 1;
    if (C.errors > MAX_ERRORS) {
        ec_diag_add(diags, EC_SEV_ERROR, first, 0, 0, 0, 0, "too many errors; stopping");
    }
    EC_VEC_FREE(C.A, &C.locals);
    EC_VEC_FREE(C.A, &C.scopes);
    EC_VEC_FREE(C.A, &C.targets);
    EC_VEC_FREE(C.A, &C.blocks);
    EC_VEC_FREE(C.A, &C.labels);
    EC_VEC_FREE(C.A, &C.gotos);
    for (i = 0; i < C.nunits; i++) {
        ec_ptrmap_free(&C.units[i].own);
        ec_ptrmap_free(&C.units[i].imported);
    }
    ec_ptrmap_free(&C.host);
    ec_ptrmap_free(&C.builtins);
    return C.errors ? -1 : 0;
}
