/*
 * compile.c - bytecode generation.
 *
 * Register allocation is a simple stack: parameters and locals get fixed
 * slots for the lifetime of their scope, and temporaries are allocated above
 * them and released at the end of each statement.
 *
 * Values of composite types (structs, fixed arrays) occupy consecutive slots.
 * An lvalue is described by an Addr: a frame, global or heap location plus
 * an optional register holding a bounds-checked dynamic offset. Locals whose
 * address is taken ("boxed" by the checker) live in a one-element heap
 * object; their frame slot holds the reference.
 *
 * defer, try and goto (spec 7) are compiled with a stack of scopes:
 *  - every braced block is a scope that collects the defers seen so far;
 *  - each defer opens a handler region that covers the rest of its block;
 *    when an error is raised there, the block's landing pad runs that defer
 *    and rethrows (so the earlier defers run too);
 *  - a try statement opens a region whose target is its catch block;
 *  - leaving scopes early (return, break, continue, goto) emits copies of
 *    the pending defers inline, innermost first, with the regions of the
 *    scopes being left suspended while the copies run.
 */
#include "compile/compile.h"

#include "api/state.h"
#include "compile/opcodes.h"
#include "compile/xsig.h"
#include "core/ptrmap.h"
#include "core/vec.h"
#include "front/intern.h"
#include "sema/check.h"
#include "sema/types.h"
#include "vm/stdlib.h"

#include <string.h>

const unsigned char ec_op_nargs[OP__COUNT] = {
#define X(name, n) n,
    EC_OPCODES(X)
#undef X
};

const char *const ec_op_names[OP__COUNT] = {
#define X(name, n) #name,
    EC_OPCODES(X)
#undef X
};

#define MAX_FRAME_SLOTS (1 << 26)

enum { A_FRAME, A_GLOBAL, A_HEAP };

typedef struct Addr {
    int     space;
    int32_t base; /* frame slot, global slot, or constant offset into the heap object */
    int32_t offr; /* register with an extra slot offset, or -1 */
    int32_t objr; /* A_HEAP: register holding the ec_Dyn */
    int     own;  /* offr is a temporary that may be updated in place */
} Addr;

typedef EC_VEC(int32_t) PatchList;

typedef struct LoopCtx {
    const ec_Stmt *stmt;
    PatchList      breaks;
    PatchList      conts;
    size_t         scope_depth; /* scopes open when the loop began */
} LoopCtx;

enum { SC_BLOCK, SC_TRY };

typedef struct Scope {
    int            kind;
    const ec_Stmt *block;  /* SC_BLOCK */
    int32_t        eslot;  /* SC_BLOCK: error slots for the landing pads, or -1 */
    size_t         first;  /* SC_BLOCK: its defers are defers[first .. first + n) */
    size_t         n;
    int32_t        region; /* SC_TRY */
} Scope;

typedef struct DeferEnt {
    ec_Stmt *body;
    int32_t  region;
} DeferEnt;

/* A handler region: pc intervals that share one target. */
typedef struct Region {
    int32_t  open;   /* start of the current interval, or -1 when suspended */
    int32_t  target;
    int32_t  slot;
    uint32_t depth;
    int      catches; /* a try (not a defer's landing pad, which rethrows) */
} Region;

typedef struct GotoPatch {
    int32_t        at;
    const ec_Stmt *target;
} GotoPatch;

typedef struct FuncState {
    EC_VEC(int32_t)    code;
    EC_VEC(uint32_t)   lines;
    EC_VEC(uint32_t)   cols;
    EC_VEC(LoopCtx)    loops;
    EC_VEC(Scope)      scopes;
    EC_VEC(DeferEnt)   defers;
    EC_VEC(Region)     regions;
    EC_VEC(ec_Handler) handlers; /* target holds a region index until finish_func */
    EC_VEC(GotoPatch)  gotos;
    ec_PtrMap          labels;   /* labeled ec_Stmt* -> pc + 1 */
    EC_VEC(ec_LocalVar) locals;  /* debug info (Comp.debug); end == OPEN while in scope */
    uint32_t           nregions_made;
    int32_t            top, max;
    ec_Pos             pos;
} FuncState;

typedef struct Comp {
    ec_State    *S;
    ec_Alloc    *A;
    ec_Module   *M;
    const ec_Ast *ast;
    const ec_Ast *host;   /* host declarations (may be NULL) */
    int          unit;    /* index of this file in the load */
    ec_Module  **mods;    /* the module of each file of the load */
    FuncState   *fs;

    EC_VEC(const ec_Func *) fref;  /* M->fref: own functions, then imported ones */
    EC_VEC(ec_Module *)     gmods; /* M->gmods: files whose globals it uses */
    ec_PtrMap            fref_of;  /* imported ec_Func* -> fref index + 1 */
    ec_PtrMap            gmod_of;  /* ec_Module* -> gmods index + 1 */

    EC_VEC(ec_String *)  strings;
    EC_VEC(ec_Layout)    layouts;
    EC_VEC(ec_EnumInfo)  enums;
    EC_VEC(ec_CImage)    cimages;
    EC_VEC(ec_MapInfo)   maps;
    ec_PtrMap            map_of;    /* map ec_Type* -> maps index + 1 */
    EC_VEC(ec_Fmt)       fmts;
    ec_PtrMap            layout_of; /* ec_Type* -> index + 1 */
    ec_PtrMap            enum_of;   /* ec_Type* -> index + 1 */
    ec_PtrMap            desc_of;   /* ec_Type* -> its value descriptor (debug info) */
    int                  debug;     /* record local variables (ec_Config.debug_info) */

    int err;       /* out of memory */
    int too_large; /* a limit was reported */
} Comp;

/* ---- emission ------------------------------------------------------------- */

static void emit_word(Comp *C, int32_t w) {
    FuncState *fs = C->fs;
    EC_VEC_PUSH(C->A, &fs->code, w, &C->err);
    EC_VEC_PUSH(C->A, &fs->lines, fs->pos.line, &C->err);
    EC_VEC_PUSH(C->A, &fs->cols, fs->pos.col, &C->err);
}

static int32_t here(const Comp *C) {
    return (int32_t)C->fs->code.count;
}

/* Emits an instruction; returns the index of its first operand. */
static int32_t emitv(Comp *C, ec_Op op, const int32_t *args) {
    int32_t first;
    unsigned i;
    emit_word(C, (int32_t)op);
    first = here(C);
    for (i = 0; i < ec_op_nargs[op]; i++) emit_word(C, args[i]);
    return first;
}

#define EMIT(C, op, ...) emitv((C), (op), (const int32_t[]){__VA_ARGS__})

static void patch(Comp *C, int32_t at, int32_t target) {
    if (!C->err && at >= 0 && (size_t)at < C->fs->code.count) C->fs->code.items[at] = target;
}

static void patch_all(Comp *C, PatchList *l, int32_t target) {
    size_t i;
    for (i = 0; i < l->count; i++) patch(C, l->items[i], target);
}

static void set_pos(Comp *C, const ec_Expr *e) {
    if (e) C->fs->pos = e->span.start;
}

/* ---- handler regions ------------------------------------------------------- */

static int32_t region_new(Comp *C, int32_t slot, int catches) {
    FuncState *fs = C->fs;
    Region r;
    r.catches = catches;
    r.open = here(C);
    r.target = -1;
    r.slot = slot;
    r.depth = ++fs->nregions_made;
    EC_VEC_PUSH(C->A, &fs->regions, r, &C->err);
    return C->err ? -1 : (int32_t)fs->regions.count - 1;
}

/* Close the region's current interval. Returns 1 if it was open. */
static int region_suspend(Comp *C, int32_t ri) {
    FuncState *fs = C->fs;
    Region *r;
    if (C->err || ri < 0) return 0;
    r = &fs->regions.items[ri];
    if (r->open < 0) return 0;
    if (here(C) > r->open) {
        ec_Handler h;
        h.start = (uint32_t)r->open;
        h.end = (uint32_t)here(C);
        h.target = (uint32_t)ri;
        h.slot = (uint32_t)r->slot;
        h.depth = r->depth;
        h.catches = (uint32_t)r->catches;
        EC_VEC_PUSH(C->A, &fs->handlers, h, &C->err);
    }
    r->open = -1;
    return 1;
}

static void region_resume(Comp *C, int32_t ri) {
    if (C->err || ri < 0) return;
    C->fs->regions.items[ri].open = here(C);
}

static void region_set_target(Comp *C, int32_t ri) {
    if (C->err || ri < 0) return;
    C->fs->regions.items[ri].target = here(C);
}

/* ---- debug info -------------------------------------------------------------- */

#define OPEN UINT32_MAX

static const char *local_desc(Comp *C, const ec_Type *t) {
    char *tmp;
    const char *d = (const char *)ec_ptrmap_get(&C->desc_of, t);
    if (d) return d;
    tmp = ec_type_show_desc(C->A, t);
    if (!tmp) {
        C->err = 1;
        return NULL;
    }
    d = ec_arena_strndup(&C->M->arena, tmp, strlen(tmp));
    ec_mem_free_str(C->A, tmp);
    if (!d || ec_ptrmap_put(&C->desc_of, t, (void *)d) != 0) {
        C->err = 1;
        return NULL;
    }
    return d;
}

/* End the scope of open locals at or above frame slot `from` here. */
static void close_locals(Comp *C, int32_t from) {
    FuncState *fs = C->fs;
    size_t i;
    for (i = 0; i < fs->locals.count; i++) {
        ec_LocalVar *l = &fs->locals.items[i];
        if (l->end == OPEN && l->slot >= (uint32_t)from) l->end = (uint32_t)here(C);
    }
}

/* Variable s holds its value from here on (its slot is set). */
static void add_local(Comp *C, const ec_Sym *s) {
    FuncState *fs = C->fs;
    ec_LocalVar l;
    size_t i;
    if (!C->debug || C->err || !s || !s->name || s->slot < 0) return;
    /* The checker's names die with the load: copy into the module. */
    l.name = ec_arena_strndup(&C->M->arena, s->name, strlen(s->name));
    l.desc = local_desc(C, s->type);
    if (!l.name || !l.desc) {
        C->err = 1;
        return;
    }
    l.slot = (uint32_t)s->slot;
    l.nslots = s->boxed ? 1u : (s->type->slots ? s->type->slots : 1u);
    l.start = (uint32_t)here(C);
    l.end = OPEN;
    l.boxed = s->boxed;
    /* A variable whose slots are reused (switch clauses) is out of scope. */
    for (i = 0; i < fs->locals.count; i++) {
        ec_LocalVar *o = &fs->locals.items[i];
        if (o->end == OPEN && o->slot < l.slot + l.nslots && l.slot < o->slot + o->nslots)
            o->end = l.start;
    }
    EC_VEC_PUSH(C->A, &fs->locals, l, &C->err);
}

/* The module's global variables, for debuggers. */
static void record_globals(Comp *C, const ec_Ast *ast) {
    size_t i, n = 0;
    ec_Module *M = C->M;
    for (i = 0; i < ast->ndecls; i++) {
        const ec_Decl *d = ast->decls[i];
        if (d->kind == D_VAR && d->sym && !d->is_host) n++;
    }
    if (!n) return;
    M->gvars = (ec_LocalVar *)ec_arena_alloc(&M->arena, n * sizeof *M->gvars);
    if (!M->gvars) {
        C->err = 1;
        return;
    }
    for (i = 0; i < ast->ndecls; i++) {
        const ec_Decl *d = ast->decls[i];
        ec_LocalVar *g;
        if (d->kind != D_VAR || !d->sym || d->is_host) continue;
        g = &M->gvars[M->ngvars++];
        g->name = ec_arena_strndup(&M->arena, d->sym->name, strlen(d->sym->name));
        g->desc = local_desc(C, d->sym->type);
        g->slot = (uint32_t)d->sym->slot;
        g->nslots = d->sym->type->slots;
        g->start = 0;
        g->end = OPEN;
        g->boxed = 0;
        if (!g->name || !g->desc) {
            C->err = 1;
            return;
        }
    }
}

/* ---- registers ------------------------------------------------------------- */

static int32_t alloc_slots(Comp *C, uint32_t n) {
    FuncState *fs = C->fs;
    int32_t r = fs->top;
    if (n == 0) n = 1;
    if ((int64_t)fs->top + n > MAX_FRAME_SLOTS) {
        if (!C->too_large) {
            ec_diag_add(&C->S->diags, EC_SEV_ERROR, C->ast->file, fs->pos.line, fs->pos.col, 0, 0,
                        "function needs too much local storage; use dynamic arrays for large "
                        "data");
        }
        C->too_large = 1;
        return 0;
    }
    fs->top += (int32_t)n;
    if (fs->top > fs->max) fs->max = fs->top;
    return r;
}

/* ---- types -------------------------------------------------------------------- */

static int kind_of(const ec_Type *t) {
    switch (t->kind) {
    case TY_I8: return K_I8;
    case TY_I16: return K_I16;
    case TY_I32: case TY_ENUM: return K_I32;
    case TY_I64: return K_I64;
    case TY_U8: return K_U8;
    case TY_U16: return K_U16;
    case TY_U32: return K_U32;
    case TY_U64: return K_U64;
    case TY_F32: return K_F32;
    case TY_F64: return K_F64;
    case TY_BOOL: return K_BOOL;
    case TY_CHAR: return K_CHAR;
    case TY_STRING: case TY_BYTES: return K_STR;
    default: return K_REF;
    }
}

static int64_t enum_zero(const ec_Type *t) {
    size_t i;
    for (i = 0; i < t->nmembers; i++)
        if ((int64_t)t->members[i]->cv.bits == 0) return 0;
    return t->nmembers ? (int64_t)t->members[0]->cv.bits : 0;
}

/* Does the zero value need more than zeroed slots? (Struct member defaults,
 * spec 3.8.1, count: values start from them.) */
static int needs_init(const ec_Type *t) {
    size_t i;
    if (ec_ty_has_defaults(t)) return 1;
    switch (t->kind) {
    case TY_DYNARRAY: case TY_MAP: return 1;
    case TY_ENUM: return enum_zero(t) != 0;
    case TY_ARRAY: return needs_init(t->elem);
    case TY_STRUCT:
        for (i = 0; i < t->nfields; i++)
            if (needs_init(t->fields[i].type)) return 1;
        return 0;
    default: return 0;
    }
}

typedef EC_VEC(ec_LayoutSlot) SlotVec;

static int32_t layout_index(Comp *C, const ec_Type *t);
static int32_t map_index(Comp *C, const ec_Type *t);

static void push_slot(Comp *C, SlotVec *out, uint32_t kind, uint32_t aux) {
    ec_LayoutSlot s;
    s.kind = kind;
    s.aux = aux;
    EC_VEC_PUSH(C->A, out, s, &C->err);
}

static void flatten(Comp *C, const ec_Type *t, SlotVec *out) {
    size_t i;
    switch (t->kind) {
    case TY_STRUCT:
        for (i = 0; i < t->nfields; i++) flatten(C, t->fields[i].type, out);
        return;
    case TY_ARRAY:
        for (i = 0; i < t->len && !C->err; i++) flatten(C, t->elem, out);
        return;
    case TY_F32: push_slot(C, out, LK_F32, 0); return;
    case TY_F64: push_slot(C, out, LK_F64, 0); return;
    case TY_STRING: case TY_BYTES: push_slot(C, out, LK_STR, 0); return;
    case TY_DYNARRAY: push_slot(C, out, LK_DYN, (uint32_t)layout_index(C, t->elem)); return;
    case TY_MAP: push_slot(C, out, LK_MAP, (uint32_t)map_index(C, t)); return;
    case TY_ENUM: push_slot(C, out, LK_ENUM, (uint32_t)(int32_t)enum_zero(t)); return;
    case TY_SBUF: push_slot(C, out, LK_REF, 0); return;
    case TY_PTR:
        push_slot(C, out, LK_REF, 0);
        push_slot(C, out, LK_INT, 0);
        return;
    case TY_SLICE:
        push_slot(C, out, LK_REF, 0);
        push_slot(C, out, LK_INT, 0);
        push_slot(C, out, LK_INT, 0);
        return;
    default: /* numbers, bool, char, function pointers (not heap objects) */
        push_slot(C, out, LK_INT, 0);
        return;
    }
}

/* Add a layout built from `slots` (consumed) at index `at`. */
static void set_layout(Comp *C, int32_t at, SlotVec *slots) {
    ec_Layout L;
    size_t i;
    memset(&L, 0, sizeof L);
    L.nslots = (uint32_t)slots->count;
    L.slots = (ec_LayoutSlot *)ec_arena_dup(&C->M->arena, slots->items,
                                            slots->count * sizeof *slots->items);
    if (!L.slots && L.nslots) C->err = 1;
    for (i = 0; i < slots->count; i++) {
        const ec_LayoutSlot *s = &slots->items[i];
        if (ec_lk_is_ref(s->kind)) L.has_refs = 1;
        if (s->kind == LK_DYN || s->kind == LK_MAP || (s->kind == LK_ENUM && s->aux != 0))
            L.needs_init = 1;
    }
    EC_VEC_FREE(C->A, slots);
    if (!C->err) C->layouts.items[at] = L;
}

static int32_t reserve_layout(Comp *C) {
    ec_Layout L;
    memset(&L, 0, sizeof L);
    EC_VEC_PUSH(C->A, &C->layouts, L, &C->err);
    return C->err ? 0 : (int32_t)C->layouts.count - 1;
}

static int32_t gmod_ref(Comp *C, ec_Module *m);

/* "Struct.member" in the module's arena, for runtime errors. */
static const char *def_name(Comp *C, const ec_Type *st, const ec_Field *f) {
    size_t a = strlen(st->name), b = strlen(f->name);
    char *s = (char *)ec_arena_alloc(&C->M->arena, a + b + 2);
    if (!s) {
        C->err = 1;
        return "";
    }
    memcpy(s, st->name, a);
    s[a] = '.';
    memcpy(s + a + 1, f->name, b + 1);
    return s;
}

/* Fill defs[base ...] with where each slot of a value of type t gets its
 * default value (spec 3.8.1). A member's own default covers all its slots,
 * replacing the defaults of a struct it holds. */
static void collect_defs(Comp *C, const ec_Type *t, uint32_t base, ec_DefSrc *defs) {
    size_t i;
    if (!ec_ty_has_defaults(t) || C->err) return;
    if (t->kind == TY_ARRAY) {
        for (i = 0; i < t->len && !C->err; i++)
            collect_defs(C, t->elem, base + (uint32_t)i * t->elem->slots, defs);
        return;
    }
    for (i = 0; i < t->nfields; i++) {
        const ec_Field *f = &t->fields[i];
        uint32_t at = base + f->offset, k;
        if (!f->has_default) {
            collect_defs(C, f->type, at, defs);
            continue;
        }
        if (f->fdecl->method) {
            const ec_Sym *m = f->fdecl->method->sym;
            int unit = m->unit >= 0 ? m->unit : C->unit;
            defs[at].kind = EC_DEF_FUNC;
            defs[at].fn = &C->mods[unit]->funcs[m->index];
            defs[at].name = def_name(C, t, f);
            continue;
        }
        if (f->cv.kind != CV_NONE) {
            /* a scalar constant: no global needed */
            ec_Value v;
            v.u = 0;
            if (f->cv.kind == CV_FLOAT) {
                if (f->type->kind == TY_F32) v.f32 = (float)f->cv.f;
                else v.f64 = f->cv.f;
            } else {
                v.u = f->cv.bits;
            }
            defs[at].kind = EC_DEF_CONST;
            defs[at].bits = v.u;
            continue;
        }
        {
            int unit = t->decl && t->decl->unit >= 0 ? t->decl->unit : C->unit;
            int32_t mod = unit == C->unit ? -1 : gmod_ref(C, C->mods[unit]);
            const char *name = def_name(C, t, f);
            for (k = 0; k < f->type->slots; k++) {
                defs[at + k].kind = EC_DEF_GLOBAL;
                defs[at + k].mod = mod;
                defs[at + k].slot = (uint32_t)f->dslot + k;
                defs[at + k].name = name;
            }
        }
    }
}

static int32_t layout_index(Comp *C, const ec_Type *t) {
    void *v = ec_ptrmap_get(&C->layout_of, t);
    SlotVec slots = {NULL, 0, 0};
    int32_t at;
    if (v) return (int32_t)((uintptr_t)v - 1);
    if (C->err) return 0;
    /* Reserve the index first: a struct may hold a dynamic array of itself. */
    at = reserve_layout(C);
    if (C->err) return 0;
    if (ec_ptrmap_put(&C->layout_of, t, (void *)(uintptr_t)(at + 1)) != 0) {
        C->err = 1;
        return 0;
    }
    flatten(C, t, &slots);
    set_layout(C, at, &slots);
    if (ec_ty_has_defaults(t) && !C->err && t->slots) {
        ec_DefSrc *defs = (ec_DefSrc *)ec_arena_alloc(&C->M->arena, t->slots * sizeof *defs);
        if (!defs) {
            C->err = 1;
            return 0;
        }
        memset(defs, 0, t->slots * sizeof *defs);
        collect_defs(C, t, 0, defs);
        C->layouts.items[at].defs = defs;
        C->layouts.items[at].needs_init = 1;
    }
    return at;
}

/* The module's description of map type t: its entry layout (the key's
 * slot, then the value's) and how keys compare and show. */
static int32_t map_index(Comp *C, const ec_Type *t) {
    void *v = ec_ptrmap_get(&C->map_of, t);
    SlotVec slots = {NULL, 0, 0};
    ec_MapInfo mi;
    int32_t at, lay;
    if (v) return (int32_t)((uintptr_t)v - 1);
    if (C->err) return 0;
    memset(&mi, 0, sizeof mi);
    EC_VEC_PUSH(C->A, &C->maps, mi, &C->err);
    if (C->err) return 0;
    at = (int32_t)C->maps.count - 1;
    /* Registered first: the value may be a struct holding a map of itself. */
    if (ec_ptrmap_put(&C->map_of, t, (void *)(uintptr_t)(at + 1)) != 0) {
        C->err = 1;
        return 0;
    }
    lay = reserve_layout(C);
    if (C->err) return 0;
    flatten(C, t->key, &slots);
    flatten(C, t->elem, &slots);
    set_layout(C, lay, &slots);
    mi.entry_layout = (uint32_t)lay;
    mi.strkey = t->key->kind == TY_STRING || t->key->kind == TY_BYTES;
    mi.keydesc = local_desc(C, t->key);
    if (!C->err) C->maps.items[at] = mi;
    return at;
}

typedef EC_VEC(ec_CImageField) CFieldVec;

static int32_t enum_index(Comp *C, const ec_Type *t);

/* The scalars of plain-data type t at value slot `slot` and C offset `off`. */
static void cimage_flatten(Comp *C, const ec_Type *t, uint32_t slot, uint64_t off,
                           CFieldVec *out) {
    ec_CImageField f;
    uint64_t size, align;
    size_t i;
    memset(&f, 0, sizeof f);
    switch (t->kind) {
    case TY_BOOL: f.k = 'b'; break;
    case TY_CHAR: f.k = 'c'; break;
    case TY_I8: f.k = 'a'; break;
    case TY_I16: f.k = 'h'; break;
    case TY_I32: f.k = 'i'; break;
    case TY_I64: f.k = 'l'; break;
    case TY_U8: f.k = 'y'; break;
    case TY_U16: f.k = 't'; break;
    case TY_U32: f.k = 'u'; break;
    case TY_U64: f.k = 'U'; break;
    case TY_F32: f.k = 'f'; break;
    case TY_F64: f.k = 'd'; break;
    case TY_ENUM:
        f.k = 'e';
        f.en = enum_index(C, t);
        break;
    case TY_ARRAY:
        ec_ty_c_layout(t->elem, &size, &align);
        for (i = 0; i < t->len; i++)
            cimage_flatten(C, t->elem, slot + (uint32_t)i * t->elem->slots, off + i * size, out);
        return;
    case TY_STRUCT: {
        uint64_t o = off;
        for (i = 0; i < t->nfields; i++) {
            ec_ty_c_layout(t->fields[i].type, &size, &align);
            if (align) o = (o + align - 1) / align * align;
            cimage_flatten(C, t->fields[i].type, slot + t->fields[i].offset, o, out);
            o += size;
        }
        return;
    }
    default:
        C->err = 1; /* the checker admits plain data only */
        return;
    }
    f.slot = slot;
    f.off = (uint32_t)off;
    EC_VEC_PUSH(C->A, out, f, &C->err);
}

/* The index of a new byte image of plain-data type t. */
static int32_t cimage_index(Comp *C, const ec_Type *t) {
    CFieldVec fields = {NULL, 0, 0};
    ec_CImage img;
    uint64_t size, align;
    ec_ty_c_layout(t, &size, &align);
    cimage_flatten(C, t, 0, 0, &fields);
    memset(&img, 0, sizeof img);
    img.size = (uint32_t)size;
    img.nslots = t->slots;
    img.nfields = (uint32_t)fields.count;
    img.fields = (ec_CImageField *)ec_arena_dup(&C->M->arena, fields.items,
                                                fields.count * sizeof *fields.items);
    if (fields.count && !img.fields) C->err = 1;
    EC_VEC_FREE(C->A, &fields);
    EC_VEC_PUSH(C->A, &C->cimages, img, &C->err);
    return C->err ? 0 : (int32_t)C->cimages.count - 1;
}

static int32_t enum_index(Comp *C, const ec_Type *t) {
    void *v = ec_ptrmap_get(&C->enum_of, t);
    ec_EnumInfo info;
    size_t i;
    if (v) return (int32_t)((uintptr_t)v - 1);
    info.name = ec_arena_strndup(&C->M->arena, t->name, strlen(t->name));
    info.count = (uint32_t)t->nmembers;
    info.values = (int32_t *)ec_arena_alloc(&C->M->arena, (t->nmembers + 1) * sizeof(int32_t));
    if (!info.name || !info.values) {
        C->err = 1;
        return 0;
    }
    for (i = 0; i < t->nmembers; i++) info.values[i] = (int32_t)t->members[i]->cv.bits;
    EC_VEC_PUSH(C->A, &C->enums, info, &C->err);
    if (ec_ptrmap_put(&C->enum_of, t, (void *)(uintptr_t)C->enums.count) != 0) C->err = 1;
    return (int32_t)C->enums.count - 1;
}

static int32_t string_index(Comp *C, const char *s, size_t len) {
    size_t i;
    ec_String *str;
    for (i = 0; i < C->strings.count; i++) {
        ec_String *e = C->strings.items[i];
        if (ec_str_len(e) == len && memcmp(ec_str_data(e), s, len) == 0) return (int32_t)i;
    }
    str = ec_str_new(C->S, s, len);
    if (!str) {
        C->err = 1;
        return 0;
    }
    str->obj.pinned = 1;
    EC_VEC_PUSH(C->A, &C->strings, str, &C->err);
    return (int32_t)C->strings.count - 1;
}

/* ---- constants and simple moves ---------------------------------------------------- */

static void emit_imm(Comp *C, int32_t dst, ec_Value v) {
    EMIT(C, OP_LOADI, dst, (int32_t)(uint32_t)(v.u & 0xFFFFFFFFu), (int32_t)(uint32_t)(v.u >> 32));
}

static void load_const(Comp *C, const ec_Expr *e, int32_t dst) {
    ec_Value v;
    v.u = 0;
    switch (e->cv.kind) {
    case CV_STR:
        EMIT(C, OP_LOADS, dst, string_index(C, e->cv.s, e->cv.slen));
        return;
    case CV_FLOAT:
        if (e->type->kind == TY_F32) v.f32 = (float)e->cv.f;
        else v.f64 = e->cv.f;
        break;
    default:
        v.u = e->cv.bits;
        break;
    }
    emit_imm(C, dst, v);
}

static void load_int(Comp *C, int32_t dst, int64_t x) {
    ec_Value v;
    v.i = x;
    emit_imm(C, dst, v);
}

static void move(Comp *C, int32_t dst, int32_t src, uint32_t n) {
    if (dst == src || n == 0) return;
    if (n == 1) EMIT(C, OP_MOV, dst, src);
    else EMIT(C, OP_MOVN, dst, src, (int32_t)n);
}

static void zero_into(Comp *C, const ec_Type *t, int32_t dst) {
    if (t->kind == TY_ENUM) {
        load_int(C, dst, enum_zero(t));
    } else if (needs_init(t)) {
        EMIT(C, OP_ZINIT, dst, layout_index(C, t));
    } else {
        EMIT(C, OP_ZERO, dst, (int32_t)t->slots);
    }
}

static void trap(Comp *C, const char *msg) {
    EMIT(C, OP_TRAP, string_index(C, msg, strlen(msg)));
}

/* Make sure a->offr can be updated in place. */
static void own_offset(Comp *C, Addr *a) {
    if (a->offr >= 0 && !a->own) {
        int32_t r = alloc_slots(C, 1);
        EMIT(C, OP_MOV, r, a->offr);
        a->offr = r;
    }
    a->own = 1;
}

/* dst (2 slots) = a pointer to the location a. */
static void make_ptr(Comp *C, const Addr *a, int32_t dst) {
    switch (a->space) {
    case A_HEAP: EMIT(C, OP_MKPTR, dst, a->objr, a->base, a->offr); break;
    case A_GLOBAL: EMIT(C, OP_MKPTR, dst, -1, a->base, a->offr); break;
    default: trap(C, "internal error: address of a value that is not on the heap"); break;
    }
}

/* box = a new heap box holding the value of type t in slots v (or zero, v < 0). */
static void new_box(Comp *C, const ec_Type *t, int32_t box, int32_t v) {
    EMIT(C, OP_NEWBOX, box, layout_index(C, t));
    if (v >= 0) EMIT(C, OP_STH, box, 0, -1, v, (int32_t)t->slots);
}

static void load_addr(Comp *C, const Addr *a, int32_t dst, uint32_t n) {
    switch (a->space) {
    case A_FRAME:
        if (a->offr < 0) move(C, dst, a->base, n);
        else EMIT(C, OP_LDF, dst, a->base, a->offr, (int32_t)n);
        break;
    case A_GLOBAL:
        if (a->offr < 0) EMIT(C, OP_GLD, dst, a->base, (int32_t)n);
        else EMIT(C, OP_LDG, dst, a->base, a->offr, (int32_t)n);
        break;
    default:
        EMIT(C, OP_LDH, dst, a->objr, a->base, a->offr, (int32_t)n);
        break;
    }
}

static void store_addr(Comp *C, const Addr *a, int32_t src, uint32_t n) {
    switch (a->space) {
    case A_FRAME:
        if (a->offr < 0) move(C, a->base, src, n);
        else EMIT(C, OP_STF, a->base, a->offr, src, (int32_t)n);
        break;
    case A_GLOBAL:
        if (a->offr < 0) EMIT(C, OP_GST, a->base, src, (int32_t)n);
        else EMIT(C, OP_STG, a->base, a->offr, src, (int32_t)n);
        break;
    default:
        EMIT(C, OP_STH, a->objr, a->base, a->offr, src, (int32_t)n);
        break;
    }
}

/* ---- expressions ---------------------------------------------------------------------- */

static void expr_into(Comp *C, ec_Expr *e, int32_t dst);
static int32_t expr_reg(Comp *C, ec_Expr *e);
static void call_into(Comp *C, ec_Expr *e, int32_t dst);

static int has_side_effects(const ec_Expr *e) {
    size_t i;
    if (!e) return 0;
    switch (e->kind) {
    case E_ASSIGN: case E_INCDEC: case E_CALL: return 1;
    case E_UNARY: return has_side_effects(e->u.unary.x);
    case E_BINARY: return has_side_effects(e->u.binary.l) || has_side_effects(e->u.binary.r);
    case E_COND:
        return has_side_effects(e->u.cond.c) || has_side_effects(e->u.cond.a) ||
               has_side_effects(e->u.cond.b);
    case E_MEMBER: return has_side_effects(e->u.member.x);
    case E_INDEX: return has_side_effects(e->u.index.x) || has_side_effects(e->u.index.idx);
    case E_SLICE:
        return has_side_effects(e->u.slice.x) || has_side_effects(e->u.slice.lo) ||
               has_side_effects(e->u.slice.hi);
    case E_CAST: return has_side_effects(e->u.cast.x);
    case E_CONV: return has_side_effects(e->u.conv.x);
    case E_COMPOUND:
        for (i = 0; i < e->u.compound.init.count; i++)
            if (has_side_effects(e->u.compound.init.items[i].value)) return 1;
        return 0;
    case E_INITLIST:
        for (i = 0; i < e->u.initlist.count; i++)
            if (has_side_effects(e->u.initlist.items[i].value)) return 1;
        return 0;
    default: return 0;
    }
}

static int is_const_scalar(const ec_Expr *e) {
    return e->cv.kind != CV_NONE && e->type->slots == 1;
}

/* An integer constant usable as an int32 immediate for operations of kind k
 * (an integer kind): its value as the register holds it. */
static int small_int_const(const ec_Expr *e, int k, int32_t *out) {
    int64_t v;
    if (!is_const_scalar(e) || e->cv.kind != CV_INT || !ec_kind_is_int(k)) return 0;
    if (!ec_kind_is_int(kind_of(e->type))) return 0;
    v = (int64_t)e->cv.bits;
    if (ec_kind_is_signed(kind_of(e->type)) ? (v < INT32_MIN || v > INT32_MAX)
                                            : (e->cv.bits > (uint64_t)INT32_MAX))
        return 0;
    if (!ec_kind_is_signed(k) && v < 0) return 0;
    *out = (int32_t)v;
    return 1;
}

/* The M->fref index of a function of this load (own or imported). */
static int32_t func_ref(Comp *C, const ec_Sym *f) {
    const ec_Func *fn;
    void *v;
    if (f->unit == C->unit || f->unit < 0) return f->index;
    fn = &C->mods[f->unit]->funcs[f->index];
    v = ec_ptrmap_get(&C->fref_of, fn);
    if (v) return (int32_t)((uintptr_t)v - 1);
    EC_VEC_PUSH(C->A, &C->fref, fn, &C->err);
    if (C->err) return 0;
    if (ec_ptrmap_put(&C->fref_of, fn, (void *)(uintptr_t)C->fref.count) != 0) C->err = 1;
    return (int32_t)C->fref.count - 1;
}

/* The M->gmods index of another file's module. */
static int32_t gmod_ref(Comp *C, ec_Module *m) {
    void *v = ec_ptrmap_get(&C->gmod_of, m);
    if (v) return (int32_t)((uintptr_t)v - 1);
    EC_VEC_PUSH(C->A, &C->gmods, m, &C->err);
    if (C->err) return 0;
    if (ec_ptrmap_put(&C->gmod_of, m, (void *)(uintptr_t)C->gmods.count) != 0) C->err = 1;
    return (int32_t)C->gmods.count - 1;
}

/* Compute the location of e. Non-lvalues are evaluated into a temporary. */
static void addr_of(Comp *C, ec_Expr *e, Addr *a) {
    a->offr = -1;
    a->objr = -1;
    a->own = 0;
    switch (e->kind) {
    case E_IDENT: {
        ec_Sym *s = e->u.ident.sym;
        if (s && s->kind == SYM_VAR && !is_const_scalar(e)) {
            if (s->boxed && !s->is_global) {
                a->space = A_HEAP;
                a->objr = s->slot;
                a->base = 0;
                return;
            }
            if (s->is_global && s->unit >= 0 && s->unit != C->unit) {
                /* another file's global: in its module's globals object */
                a->space = A_HEAP;
                a->objr = alloc_slots(C, 1);
                a->base = s->slot;
                EMIT(C, OP_LDGOBJ, a->objr, gmod_ref(C, C->mods[s->unit]),
                     string_index(C, s->name, strlen(s->name)));
                return;
            }
            a->space = s->is_global ? A_GLOBAL : A_FRAME;
            a->base = s->slot;
            return;
        }
        break;
    }
    case E_MEMBER:
        if (e->u.member.field >= 0) {
            const ec_Type *st = e->u.member.x->type;
            if (e->u.member.arrow) {
                int32_t p = expr_reg(C, e->u.member.x);
                st = st->elem;
                a->space = A_HEAP;
                a->objr = p;
                a->offr = p + 1;
                a->base = (int32_t)st->fields[e->u.member.field].offset;
                return;
            }
            addr_of(C, e->u.member.x, a);
            a->base += (int32_t)st->fields[e->u.member.field].offset;
            return;
        }
        break;
    case E_UNARY:
        if (e->u.unary.op == TK_STAR) {
            int32_t p = expr_reg(C, e->u.unary.x);
            a->space = A_HEAP;
            a->objr = p;
            a->offr = p + 1;
            a->base = 0;
            return;
        }
        break;
    case E_INDEX: {
        const ec_Type *xt = e->u.index.x->type;
        int32_t idx;
        int sgn = ec_ty_is_signed(e->u.index.idx->type);
        if (xt->kind == TY_ARRAY) {
            addr_of(C, e->u.index.x, a);
            idx = expr_reg(C, e->u.index.idx);
            set_pos(C, e);
            if (a->offr < 0) {
                a->offr = alloc_slots(C, 1);
                a->own = 1;
                EMIT(C, OP_IDX, a->offr, idx, (int32_t)xt->len, (int32_t)xt->elem->slots, sgn, 0);
            } else {
                own_offset(C, a);
                EMIT(C, OP_IDX, a->offr, idx, (int32_t)xt->len, (int32_t)xt->elem->slots, sgn, 1);
            }
            return;
        }
        if (xt->kind == TY_DYNARRAY) {
            int32_t obj = expr_reg(C, e->u.index.x);
            idx = expr_reg(C, e->u.index.idx);
            set_pos(C, e);
            a->space = A_HEAP;
            a->base = 0;
            a->objr = obj;
            a->offr = alloc_slots(C, 1);
            a->own = 1;
            EMIT(C, OP_DIDX, a->offr, obj, idx, (int32_t)xt->elem->slots, sgn);
            return;
        }
        if (xt->kind == TY_MAP) {
            /* The entry's location, used at once: entries move when the map
             * changes, so map element addresses never escape (the checker
             * rejects &m[k]). */
            int32_t m = expr_reg(C, e->u.index.x);
            int32_t k = expr_reg(C, e->u.index.idx);
            int32_t r = alloc_slots(C, 2);
            set_pos(C, e);
            EMIT(C, OP_MREF, r, m, k);
            a->space = A_HEAP;
            a->base = 0;
            a->objr = r;
            a->offr = r + 1;
            a->own = 1;
            return;
        }
        if (xt->kind == TY_SLICE) {
            int32_t sl = expr_reg(C, e->u.index.x);
            idx = expr_reg(C, e->u.index.idx);
            set_pos(C, e);
            a->space = A_HEAP;
            a->base = 0;
            a->objr = sl;
            a->offr = alloc_slots(C, 1);
            a->own = 1;
            EMIT(C, OP_SIDXS, a->offr, sl, idx, (int32_t)xt->elem->slots, sgn);
            return;
        }
        break;
    }
    default:
        break;
    }
    a->space = A_FRAME;
    a->base = alloc_slots(C, e->type->slots);
    expr_into(C, e, a->base);
}

/* Evaluate e and return the register holding its value. Plain local
 * variables are returned in place, without a copy. */
static int32_t expr_reg(Comp *C, ec_Expr *e) {
    int32_t r;
    if (!is_const_scalar(e) &&
        (e->kind == E_IDENT || (e->kind == E_MEMBER && e->u.member.field >= 0))) {
        Addr a;
        addr_of(C, e, &a);
        if (a.space == A_FRAME && a.offr < 0) return a.base;
        r = alloc_slots(C, e->type->slots);
        set_pos(C, e);
        load_addr(C, &a, r, e->type->slots);
        return r;
    }
    r = alloc_slots(C, e->type->slots);
    expr_into(C, e, r);
    return r;
}

static void init_into(Comp *C, const ec_InitList *il, const ec_Type *t, int32_t dst) {
    size_t i;
    if (t->kind == TY_DYNARRAY) {
        EMIT(C, OP_NEWDYN, dst, layout_index(C, t->elem));
        for (i = 0; i < il->count; i++) {
            int32_t r = expr_reg(C, il->items[i].value);
            EMIT(C, OP_APUSH, dst, r);
        }
        return;
    }
    if (t->kind == TY_SLICE) {
        /* A slice initializer allocates a new array for its elements. */
        uint32_t esz = t->elem->slots;
        int32_t cnt = alloc_slots(C, 1);
        load_int(C, cnt, (int64_t)il->count);
        EMIT(C, OP_NEWARR, dst, layout_index(C, t->elem), cnt, 1);
        for (i = 0; i < il->count; i++) {
            const ec_InitItem *it = &il->items[i];
            int32_t mark = C->fs->top;
            int32_t v = alloc_slots(C, esz);
            expr_into(C, it->value, v);
            EMIT(C, OP_STH, dst, (int32_t)(it->slot * (int64_t)esz), -1, v, (int32_t)esz);
            C->fs->top = mark;
        }
        return;
    }
    zero_into(C, t, dst);
    for (i = 0; i < il->count; i++) {
        const ec_InitItem *it = &il->items[i];
        int32_t pos = t->kind == TY_STRUCT
                          ? dst + (int32_t)t->fields[it->slot].offset
                          : dst + (int32_t)(it->slot * (int64_t)t->elem->slots);
        expr_into(C, it->value, pos);
    }
}

static ec_Op arith_op(ec_TokKind op) {
    switch (op) {
    case TK_PLUS: case TK_PLUS_ASSIGN: return OP_ADD;
    case TK_MINUS: case TK_MINUS_ASSIGN: return OP_SUB;
    case TK_STAR: case TK_STAR_ASSIGN: return OP_MUL;
    case TK_SLASH: case TK_SLASH_ASSIGN: return OP_DIV;
    case TK_PERCENT: case TK_PERCENT_ASSIGN: return OP_MOD;
    case TK_AMP: case TK_AMP_ASSIGN: return OP_BAND;
    case TK_PIPE: case TK_PIPE_ASSIGN: return OP_BOR;
    case TK_CARET: case TK_CARET_ASSIGN: return OP_BXOR;
    case TK_SHL: case TK_SHL_ASSIGN: return OP_SHL;
    case TK_SHR: case TK_SHR_ASSIGN: return OP_SHR;
    case TK_EQ: return OP_EQ;
    case TK_NE: return OP_NE;
    case TK_LT: return OP_LT;
    case TK_LE: return OP_LE;
    case TK_GT: return OP_GT;
    case TK_GE: return OP_GE;
    default: return OP_NOP;
    }
}

/* d = a OP b for operand type t (rt: type of b, for shifts). */
static void emit_binop(Comp *C, ec_TokKind tok, const ec_Type *t, const ec_Type *rt, int32_t d,
                       int32_t a, int32_t b) {
    ec_Op op = arith_op(tok);
    if (t->kind == TY_STRING && op == OP_ADD) {
        EMIT(C, OP_CONCAT, d, a, b);
    } else if ((t->kind == TY_STRUCT || t->kind == TY_PTR || t->kind == TY_FUNC) &&
               (op == OP_EQ || op == OP_NE)) {
        EMIT(C, op == OP_EQ ? OP_EQN : OP_NEN, d, a, b, layout_index(C, t));
    } else if (op == OP_SHL || op == OP_SHR) {
        EMIT(C, op, d, a, b, kind_of(t), kind_of(rt));
    } else {
        EMIT(C, op, d, a, b, kind_of(t));
    }
}

static void binary_into(Comp *C, ec_Expr *e, int32_t dst) {
    ec_TokKind op = e->u.binary.op;
    ec_Expr *l = e->u.binary.l, *r = e->u.binary.r;
    int32_t a, b;

    if (op == TK_ANDAND || op == TK_OROR) {
        int32_t j;
        expr_into(C, l, dst);
        set_pos(C, e);
        j = EMIT(C, op == TK_ANDAND ? OP_JF : OP_JT, dst, 0) + 1;
        expr_into(C, r, dst);
        patch(C, j, here(C));
        return;
    }
    {
        /* x + k, x - k with a small constant k: one instruction. */
        int k = kind_of(e->u.binary.optype);
        int32_t imm;
        if ((op == TK_PLUS || op == TK_MINUS) && (k == K_I32 || k == K_I64) &&
            small_int_const(r, k, &imm)) {
            a = expr_reg(C, l);
            set_pos(C, e);
            EMIT(C, op == TK_PLUS ? OP_ADDI : OP_SUBI, dst, a, imm, k);
            return;
        }
    }
    a = expr_reg(C, l);
    if (has_side_effects(r) && (l->kind == E_IDENT || l->kind == E_MEMBER)) {
        /* Keep left-to-right order: the right side may change the left. */
        int32_t t = alloc_slots(C, l->type->slots);
        move(C, t, a, l->type->slots);
        a = t;
    }
    b = expr_reg(C, r);
    set_pos(C, e);
    emit_binop(C, op, e->u.binary.optype, r->type, dst, a, b);
}

/* Signed 64-bit register holding the slice bound e, or -1 if absent. */
static int32_t bound_reg(Comp *C, ec_Expr *e) {
    int32_t r;
    if (!e) return -1;
    r = expr_reg(C, e);
    if (!ec_ty_is_signed(e->type)) {
        int32_t t = alloc_slots(C, 1);
        EMIT(C, OP_CONV, t, r, kind_of(e->type), K_I64);
        r = t;
    }
    return r;
}

/* dst (3 slots) = a slice over the whole fixed-size array x. An array that
 * is not stored on the heap (a temporary) is copied into a new box. */
static void array_slice(Comp *C, ec_Expr *x, int32_t dst) {
    const ec_Type *t = x->type;
    Addr a;
    addr_of(C, x, &a);
    set_pos(C, x);
    if (a.space == A_FRAME) {
        int32_t v = a.base;
        if (a.offr >= 0) {
            v = alloc_slots(C, t->slots);
            load_addr(C, &a, v, t->slots);
        }
        new_box(C, t, dst, v);
        load_int(C, dst + 1, 0);
    } else {
        make_ptr(C, &a, dst);
    }
    load_int(C, dst + 2, (int64_t)t->len);
}

static void conv_into(Comp *C, ec_Expr *x, const ec_Type *to, int32_t dst) {
    const ec_Type *from = x->type;
    int fk = kind_of(from), tk = kind_of(to);
    int32_t r;
    if (from->kind == TY_NULL) {
        EMIT(C, OP_ZERO, dst, (int32_t)to->slots);
        return;
    }
    if (to->kind == TY_SLICE && from->kind == TY_ARRAY) {
        array_slice(C, x, dst);
        return;
    }
    if (to->kind == TY_SLICE && from->kind == TY_DYNARRAY) {
        r = expr_reg(C, x);
        EMIT(C, OP_DSLICE, dst, r);
        return;
    }
    if (to->kind == TY_SLICE || to->kind == TY_PTR || to->kind == TY_FUNC) {
        expr_into(C, x, dst); /* only constness changes */
        return;
    }
    if (fk == tk) {
        if (to->kind == TY_ENUM && from->kind != TY_ENUM) {
            r = expr_reg(C, x);
            set_pos(C, x);
            EMIT(C, OP_TOENUM, dst, r, enum_index(C, to));
            return;
        }
        expr_into(C, x, dst);
        return;
    }
    r = expr_reg(C, x);
    set_pos(C, x);
    EMIT(C, OP_CONV, dst, r, fk, tk);
    if (to->kind == TY_ENUM) EMIT(C, OP_TOENUM, dst, dst, enum_index(C, to));
}

/* Is e storage inside a map's entry? (as in sema/check.c) */
static int in_map_entry(const ec_Expr *e) {
    switch (e->kind) {
    case E_MEMBER: return !e->u.member.arrow && in_map_entry(e->u.member.x);
    case E_INDEX:
        if (e->u.index.x->type->kind == TY_MAP) return 1;
        return e->u.index.x->type->kind == TY_ARRAY && in_map_entry(e->u.index.x);
    default: return 0;
    }
}

static void assign_into(Comp *C, ec_Expr *e, int32_t dst) {
    ec_Expr *lhs = e->u.assign.lhs, *rhs = e->u.assign.rhs;
    const ec_Type *t = e->type;
    uint32_t n = t->slots;
    Addr a;

    if (e->u.assign.op == TK_ASSIGN && lhs->kind == E_INDEX &&
        lhs->u.index.x->type->kind == TY_MAP) {
        /* m[k] = v: insert or replace in one step. */
        int32_t m = expr_reg(C, lhs->u.index.x);
        int32_t k = expr_reg(C, lhs->u.index.idx);
        int32_t r = alloc_slots(C, n);
        expr_into(C, rhs, r);
        set_pos(C, e);
        EMIT(C, OP_MPUT, m, k, r);
        if (dst >= 0) move(C, dst, r, n);
        return;
    }
    if (in_map_entry(lhs)) {
        /* Evaluate the right side before looking the entry up, so that it
         * cannot change the map between the lookup and the store. */
        int32_t r = alloc_slots(C, n);
        int32_t cur;
        expr_into(C, rhs, r);
        addr_of(C, lhs, &a);
        set_pos(C, e);
        if (e->u.assign.op == TK_ASSIGN) {
            store_addr(C, &a, r, n);
            if (dst >= 0) move(C, dst, r, n);
            return;
        }
        cur = alloc_slots(C, 1);
        load_addr(C, &a, cur, 1);
        emit_binop(C, e->u.assign.op, t, rhs->type, cur, cur, r);
        store_addr(C, &a, cur, 1);
        if (dst >= 0) move(C, dst, cur, 1);
        return;
    }
    addr_of(C, lhs, &a);
    if (e->u.assign.op == TK_ASSIGN) {
        /* Evaluating straight into the variable is only safe when the right
         * side cannot change the variable itself (e.g. `i = i++`). */
        if (a.space == A_FRAME && a.offr < 0 && n == 1 && !has_side_effects(rhs)) {
            expr_into(C, rhs, a.base);
            if (dst >= 0) move(C, dst, a.base, 1);
        } else {
            int32_t r = alloc_slots(C, n);
            expr_into(C, rhs, r);
            set_pos(C, e);
            store_addr(C, &a, r, n);
            if (dst >= 0) move(C, dst, r, n);
        }
        return;
    }
    {
        int direct = a.space == A_FRAME && a.offr < 0;
        int32_t cur = direct ? a.base : alloc_slots(C, 1);
        int32_t r;
        int k = kind_of(t);
        int32_t imm;
        if (!direct) load_addr(C, &a, cur, 1);
        if ((e->u.assign.op == TK_PLUS_ASSIGN || e->u.assign.op == TK_MINUS_ASSIGN) &&
            (k == K_I32 || k == K_I64) && small_int_const(rhs, k, &imm)) {
            set_pos(C, e);
            EMIT(C, e->u.assign.op == TK_PLUS_ASSIGN ? OP_ADDI : OP_SUBI, cur, cur, imm, k);
        } else {
            r = expr_reg(C, rhs);
            set_pos(C, e);
            emit_binop(C, e->u.assign.op, t, rhs->type, cur, cur, r);
        }
        if (!direct) store_addr(C, &a, cur, 1);
        if (dst >= 0) move(C, dst, cur, 1);
    }
}

static void incdec_into(Comp *C, ec_Expr *e, int32_t dst) {
    ec_Expr *x = e->u.incdec.x;
    const ec_Type *t = x->type;
    Addr a;
    int direct;
    int32_t cur, one;
    ec_Value v;

    addr_of(C, x, &a);
    direct = a.space == A_FRAME && a.offr < 0;
    cur = direct ? a.base : alloc_slots(C, 1);
    if (!direct) load_addr(C, &a, cur, 1);
    if (e->u.incdec.postfix && dst >= 0) move(C, dst, cur, 1);
    if (kind_of(t) == K_I32 || kind_of(t) == K_I64) {
        set_pos(C, e);
        EMIT(C, e->u.incdec.op == TK_INC ? OP_ADDI : OP_SUBI, cur, cur, 1, kind_of(t));
        if (!direct) store_addr(C, &a, cur, 1);
        if (!e->u.incdec.postfix && dst >= 0) move(C, dst, cur, 1);
        return;
    }
    one = alloc_slots(C, 1);
    v.u = 0;
    if (t->kind == TY_F32) v.f32 = 1.0f;
    else if (t->kind == TY_F64) v.f64 = 1.0;
    else v.u = 1;
    emit_imm(C, one, v);
    set_pos(C, e);
    EMIT(C, e->u.incdec.op == TK_INC ? OP_ADD : OP_SUB, cur, cur, one, kind_of(t));
    if (!direct) store_addr(C, &a, cur, 1);
    if (!e->u.incdec.postfix && dst >= 0) move(C, dst, cur, 1);
}

static void cond_into(Comp *C, ec_Expr *e, int32_t dst) {
    int32_t c = expr_reg(C, e->u.cond.c), jf, jend;
    jf = EMIT(C, OP_JF, c, 0) + 1;
    expr_into(C, e->u.cond.a, dst);
    jend = EMIT(C, OP_JMP, 0);
    patch(C, jf, here(C));
    expr_into(C, e->u.cond.b, dst);
    patch(C, jend, here(C));
}

static void expr_into(Comp *C, ec_Expr *e, int32_t dst) {
    if (C->err || C->too_large) return;
    set_pos(C, e);
    if (is_const_scalar(e)) {
        load_const(C, e, dst);
        return;
    }
    switch (e->kind) {
    case E_DEFAULT: { /* Type.member (spec 3.8.1) */
        const ec_Type *st = e->u.def.st;
        const ec_Field *f = &st->fields[e->u.def.field];
        int unit;
        if (f->fdecl->method) {
            EMIT(C, OP_LOADF, dst, func_ref(C, f->fdecl->method->sym));
            return;
        }
        unit = st->decl && st->decl->unit >= 0 ? st->decl->unit : C->unit;
        {
            const char *name = def_name(C, st, f);
            EMIT(C, OP_LDDEF, dst, unit == C->unit ? -1 : gmod_ref(C, C->mods[unit]), f->dslot,
                 (int32_t)f->type->slots, string_index(C, name, strlen(name)));
        }
        return;
    }
    case E_IDENT: case E_MEMBER: case E_INDEX: {
        const ec_Type *xt;
        if (e->kind == E_IDENT && e->u.ident.sym && e->u.ident.sym->kind == SYM_FUNC) {
            EMIT(C, OP_LOADF, dst, func_ref(C, e->u.ident.sym));
            return;
        }
        if (e->kind == E_MEMBER && e->u.member.field < 0) {
            int32_t x = expr_reg(C, e->u.member.x);
            set_pos(C, e);
            xt = e->u.member.x->type;
            if (xt->kind == TY_STRING || xt->kind == TY_BYTES) EMIT(C, OP_SLEN, dst, x);
            else if (xt->kind == TY_SLICE) EMIT(C, OP_MOV, dst, x + 2);
            else if (xt->kind == TY_MAP) EMIT(C, OP_MLEN, dst, x);
            else EMIT(C, OP_DLEN, dst, x);
            return;
        }
        if (e->kind == E_INDEX && (e->u.index.x->type->kind == TY_STRING ||
                                   e->u.index.x->type->kind == TY_BYTES)) {
            int32_t s = expr_reg(C, e->u.index.x);
            int32_t i = expr_reg(C, e->u.index.idx);
            set_pos(C, e);
            EMIT(C, OP_SIDX, dst, s, i,
                 ec_ty_is_signed(e->u.index.idx->type) |
                     (e->u.index.x->type->kind == TY_BYTES ? 2 : 0));
            return;
        }
        {
            Addr a;
            addr_of(C, e, &a);
            set_pos(C, e);
            load_addr(C, &a, dst, e->type->slots);
        }
        return;
    }
    case E_SLICE: {
        const ec_Type *xt = e->u.slice.x->type;
        int32_t lo, hi;
        if (xt->kind != TY_STRING && xt->kind != TY_BYTES) {
            /* Build the whole slice in dst, then narrow it. Bounds are
             * evaluated after the operand, left to right. */
            int32_t full = alloc_slots(C, 3);
            if (xt->kind == TY_ARRAY) array_slice(C, e->u.slice.x, full);
            else if (xt->kind == TY_DYNARRAY) EMIT(C, OP_DSLICE, full, expr_reg(C, e->u.slice.x));
            else expr_into(C, e->u.slice.x, full);
            lo = bound_reg(C, e->u.slice.lo);
            hi = bound_reg(C, e->u.slice.hi);
            set_pos(C, e);
            if (lo >= 0 || hi >= 0) EMIT(C, OP_SUBSL, full, lo, hi, (int32_t)xt->elem->slots);
            move(C, dst, full, 3);
            return;
        }
        /* SUBSTR takes signed 64-bit bounds; unsigned bounds are converted
         * (with a range check) first. */
        {
            int32_t str = expr_reg(C, e->u.slice.x);
            lo = bound_reg(C, e->u.slice.lo);
            if (lo < 0) {
                lo = alloc_slots(C, 1);
                load_int(C, lo, 0);
            }
            hi = bound_reg(C, e->u.slice.hi);
            if (hi < 0) {
                hi = alloc_slots(C, 1);
                EMIT(C, OP_SLEN, hi, str);
            }
            set_pos(C, e);
            EMIT(C, OP_SUBSTR, dst, str, lo, hi, xt->kind == TY_BYTES);
        }
        return;
    }
    case E_UNARY: {
        int32_t x;
        if (e->u.unary.op == TK_PLUS) {
            expr_into(C, e->u.unary.x, dst);
            return;
        }
        if (e->u.unary.op == TK_AMP) {
            Addr a;
            addr_of(C, e->u.unary.x, &a);
            set_pos(C, e);
            make_ptr(C, &a, dst);
            return;
        }
        if (e->u.unary.op == TK_STAR) {
            Addr a;
            addr_of(C, e, &a);
            set_pos(C, e);
            load_addr(C, &a, dst, e->type->slots);
            return;
        }
        x = expr_reg(C, e->u.unary.x);
        set_pos(C, e);
        switch (e->u.unary.op) {
        case TK_MINUS: EMIT(C, OP_NEG, dst, x, kind_of(e->type)); break;
        case TK_TILDE: EMIT(C, OP_BNOT, dst, x, kind_of(e->type)); break;
        default: EMIT(C, OP_NOT, dst, x); break;
        }
        return;
    }
    case E_INCDEC: incdec_into(C, e, dst); return;
    case E_BINARY: binary_into(C, e, dst); return;
    case E_ASSIGN: assign_into(C, e, dst); return;
    case E_COND: cond_into(C, e, dst); return;
    case E_CALL: call_into(C, e, dst); return;
    case E_CAST: conv_into(C, e->u.cast.x, e->type, dst); return;
    case E_CONV: conv_into(C, e->u.conv.x, e->type, dst); return;
    case E_COMPOUND: init_into(C, &e->u.compound.init, e->type, dst); return;
    case E_INITLIST: init_into(C, &e->u.initlist, e->type, dst); return;
    case E_NULL: EMIT(C, OP_ZERO, dst, (int32_t)(e->type->slots ? e->type->slots : 1)); return;
    case E_NEW: {
        const ec_Type *et = e->type->elem;
        if (e->u.new_.arena) {
            int32_t ar = expr_reg(C, e->u.new_.arena), n = -1, v = -1;
            if (e->u.new_.count) n = expr_reg(C, e->u.new_.count);
            if (e->u.new_.has_init) {
                v = alloc_slots(C, et->slots);
                init_into(C, &e->u.new_.init, et, v);
            }
            set_pos(C, e);
            EMIT(C, OP_ANEW, dst, layout_index(C, et), ar, n,
                 e->u.new_.count ? ec_ty_is_signed(e->u.new_.count->type) : 0);
            if (v >= 0) EMIT(C, OP_STH, dst, 0, dst + 1, v, (int32_t)et->slots);
            return;
        }
        if (e->u.new_.count) {
            int32_t n = expr_reg(C, e->u.new_.count);
            set_pos(C, e);
            EMIT(C, OP_NEWARR, dst, layout_index(C, et), n,
                 ec_ty_is_signed(e->u.new_.count->type));
            return;
        }
        {
            int32_t v = -1;
            if (e->u.new_.has_init) {
                v = alloc_slots(C, et->slots);
                init_into(C, &e->u.new_.init, et, v);
            }
            set_pos(C, e);
            new_box(C, et, dst, v);
            load_int(C, dst + 1, 0);
        }
        return;
    }
    default:
        /* Literals are constants; unsupported forms never pass the checker. */
        return;
    }
}

/* Evaluate for side effects only. */
static void expr_discard(Comp *C, ec_Expr *e) {
    switch (e->kind) {
    case E_ASSIGN: assign_into(C, e, -1); return;
    case E_INCDEC: incdec_into(C, e, -1); return;
    case E_CALL: call_into(C, e, -1); return;
    default:
        if (e->type->kind != TY_VOID) expr_reg(C, e);
        return;
    }
}

static void copy_fmt(Comp *C, const ec_Fmt *f, ec_Expr **args) {
    ec_Fmt out;
    uint32_t i, ai = 1;
    out.count = f->count;
    out.nargs = f->nargs;
    out.pieces = (ec_FmtPiece *)ec_arena_dup(&C->M->arena, f->pieces,
                                             f->count * sizeof *f->pieces);
    if (f->count && !out.pieces) {
        C->err = 1;
        return;
    }
    for (i = 0; i < out.count; i++) {
        ec_FmtPiece *p = &out.pieces[i];
        if (p->is_arg) {
            p->kind = (uint8_t)kind_of(args[ai++]->type);
        } else {
            p->text = ec_arena_strndup(&C->M->arena, p->text, p->len);
            if (!p->text) C->err = 1;
        }
    }
    EC_VEC_PUSH(C->A, &C->fmts, out, &C->err);
}

/* Evaluate the values of a formatted call (after the format string at
 * args[fpos]) into consecutive slots; returns the base register. */
static int32_t fmt_args(Comp *C, ec_Expr *e, size_t fpos, int32_t *fi, int32_t *nvals) {
    ec_Expr **args = e->u.call.args;
    size_t n = e->u.call.nargs, i;
    int32_t base = alloc_slots(C, (uint32_t)(n > fpos + 1 ? n - fpos - 1 : 1));
    for (i = fpos + 1; i < n; i++) expr_into(C, args[i], base + (int32_t)(i - fpos - 1));
    *fi = (int32_t)C->fmts.count;
    *nvals = (int32_t)(n - fpos - 1);
    copy_fmt(C, e->u.call.fmt, args + fpos);
    set_pos(C, e);
    return base;
}

static void builtin_into(Comp *C, ec_Expr *e, int32_t dst) {
    ec_Expr **args = e->u.call.args;
    size_t n = e->u.call.nargs, i;
    switch (e->u.call.builtin) {
    case BI_PRINT: {
        int32_t fi, nv, base = fmt_args(C, e, 0, &fi, &nv);
        EMIT(C, OP_PRINT, fi, base, nv);
        return;
    }
    case BI_FORMAT: {
        int32_t fi, nv, base = fmt_args(C, e, 0, &fi, &nv);
        if (dst < 0) dst = alloc_slots(C, 1);
        EMIT(C, OP_FMT, dst, fi, base, nv);
        return;
    }
    case BI_SB_APPENDF: {
        int32_t p = expr_reg(C, args[0]);
        int32_t fi, nv, base = fmt_args(C, e, 1, &fi, &nv);
        EMIT(C, OP_SBFMT, p, fi, base, nv);
        return;
    }
    case BI_TO_BYTES: {
        int32_t v = expr_reg(C, args[0]);
        if (dst < 0) dst = alloc_slots(C, 1);
        set_pos(C, e);
        EMIT(C, OP_TOBYTES, dst, v, cimage_index(C, args[0]->type));
        return;
    }
    case BI_FROM_BYTES: {
        int32_t b = expr_reg(C, args[0]);
        int32_t p = expr_reg(C, args[1]);
        if (dst < 0) dst = alloc_slots(C, 1);
        set_pos(C, e);
        EMIT(C, OP_FROMBYTES, dst, b, p, cimage_index(C, args[1]->type->elem));
        return;
    }
    case BI_COPY: {
        int32_t d = expr_reg(C, args[0]);
        int32_t s = expr_reg(C, args[1]);
        set_pos(C, e);
        EMIT(C, OP_COPY, d, s, (int32_t)args[0]->type->elem->slots);
        return;
    }
    case BI_ABS: {
        int32_t a = expr_reg(C, args[0]);
        if (dst < 0) dst = alloc_slots(C, 1);
        set_pos(C, e);
        EMIT(C, OP_ABS, dst, a, kind_of(e->type));
        return;
    }
    case BI_MIN: case BI_MAX: {
        int32_t a = expr_reg(C, args[0]);
        int32_t b = expr_reg(C, args[1]);
        if (dst < 0) return;
        EMIT(C, e->u.call.builtin == BI_MIN ? OP_MIN : OP_MAX, dst, a, b, kind_of(e->type));
        return;
    }
    case BI_CLAMP: {
        int32_t x = expr_reg(C, args[0]);
        int32_t lo = expr_reg(C, args[1]);
        int32_t hi = expr_reg(C, args[2]);
        int32_t t = alloc_slots(C, 1);
        if (dst < 0) return;
        EMIT(C, OP_MAX, t, x, lo, kind_of(e->type));
        EMIT(C, OP_MIN, dst, t, hi, kind_of(e->type));
        return;
    }
    case BI_NATIVE: {
        uint32_t slots = 0;
        int32_t base, off;
        for (i = 0; i < n; i++) slots += args[i]->type->slots;
        base = alloc_slots(C, slots);
        off = base;
        for (i = 0; i < n; i++) {
            expr_into(C, args[i], off);
            off += (int32_t)args[i]->type->slots;
        }
        if (dst < 0 && e->type->kind != TY_VOID) dst = alloc_slots(C, 1);
        set_pos(C, e);
        EMIT(C, OP_NATIVE, e->u.call.native, base, e->type->kind == TY_VOID ? -1 : dst);
        return;
    }
    case BI_REPL_SHOW: {
        const ec_Type *t = args[0]->type;
        const char *desc = e->u.call.show;
        int32_t r;
        if (t->kind == TY_VOID || !desc) { /* void, or an assignment */
            expr_discard(C, args[0]);
            r = -1;
        } else {
            r = alloc_slots(C, t->slots);
            expr_into(C, args[0], r);
        }
        if (dst < 0) return;
        set_pos(C, e);
        if (r < 0) EMIT(C, OP_LOADS, dst, string_index(C, "void\n", 5));
        else EMIT(C, OP_SHOW, dst, r, string_index(C, desc, strlen(desc)));
        return;
    }
    case BI_TO_STRING: {
        int32_t r = expr_reg(C, args[0]);
        if (dst < 0) return;
        set_pos(C, e);
        EMIT(C, OP_TOSTR, dst, r, kind_of(args[0]->type));
        return;
    }
    case BI_ASSERT: {
        int32_t c = expr_reg(C, args[0]);
        int32_t m = n > 1 ? expr_reg(C, args[1]) : c;
        set_pos(C, e);
        EMIT(C, OP_ASSERT, c, m, n > 1);
        return;
    }
    case BI_ARRAY_PUSH: {
        int32_t obj = expr_reg(C, args[0]);
        int32_t v = expr_reg(C, args[1]);
        set_pos(C, e);
        EMIT(C, OP_APUSH, obj, v);
        return;
    }
    case BI_ARRAY_POP: {
        int32_t obj = expr_reg(C, args[0]);
        if (dst < 0) dst = alloc_slots(C, e->type->slots);
        set_pos(C, e);
        EMIT(C, OP_APOP, dst, obj);
        return;
    }
    case BI_ARRAY_INSERT: {
        int32_t obj = expr_reg(C, args[0]);
        int32_t idx = expr_reg(C, args[1]);
        int32_t v = expr_reg(C, args[2]);
        set_pos(C, e);
        EMIT(C, OP_AINS, obj, idx, ec_ty_is_signed(args[1]->type), v);
        return;
    }
    case BI_ARRAY_REMOVE: {
        int32_t obj = expr_reg(C, args[0]);
        int32_t idx = expr_reg(C, args[1]);
        set_pos(C, e);
        EMIT(C, OP_AREM, obj, idx, ec_ty_is_signed(args[1]->type));
        return;
    }
    case BI_ARRAY_CLEAR: {
        int32_t obj = expr_reg(C, args[0]);
        set_pos(C, e);
        EMIT(C, OP_ACLR, obj);
        return;
    }
    case BI_MAP_CLEAR: {
        int32_t m = expr_reg(C, args[0]);
        set_pos(C, e);
        EMIT(C, OP_MCLR, m);
        return;
    }
    case BI_MAP_HAS: case BI_MAP_REMOVE: case BI_MAP_GET: {
        int32_t m = expr_reg(C, args[0]);
        int32_t k = expr_reg(C, args[1]);
        int32_t p = e->u.call.builtin == BI_MAP_GET ? expr_reg(C, args[2]) : -1;
        if (dst < 0) dst = alloc_slots(C, 1);
        set_pos(C, e);
        if (p >= 0) EMIT(C, OP_MGET, dst, m, k, p);
        else EMIT(C, e->u.call.builtin == BI_MAP_HAS ? OP_MHAS : OP_MREM, dst, m, k);
        return;
    }
    case BI_WRAPPING_ADD: case BI_WRAPPING_SUB: case BI_WRAPPING_MUL: {
        int32_t a = expr_reg(C, args[0]);
        int32_t b = expr_reg(C, args[1]);
        ec_Op op = e->u.call.builtin == BI_WRAPPING_ADD   ? OP_WADD
                   : e->u.call.builtin == BI_WRAPPING_SUB ? OP_WSUB
                                                          : OP_WMUL;
        if (dst < 0) return;
        EMIT(C, op, dst, a, b, kind_of(e->type));
        return;
    }
    default:
        return;
    }
}

static void call_into(Comp *C, ec_Expr *e, int32_t dst) {
    const ec_Sym *f = e->u.call.func;
    ec_Type *const *params;
    uint32_t argslots = 0, retslots, i;
    int32_t base, off, fr = -1;
    if (e->u.call.builtin != BI_NONE) {
        builtin_into(C, e, dst);
        return;
    }
    if (e->u.call.method) {
        /* x.:m(args) / p->:m(args): evaluate the self pointer (&x or p) once
         * into the first argument slots, then load m through it. With
         * [[delegate]] members the callee is x.d1->...->dN->m: load each
         * delegate pointer in turn, starting from the self pointer. */
        const ec_Expr *mem = e->u.call.callee;
        const ec_Expr *hops[64];
        const ec_Type *ft = mem->type, *st = e->u.call.args[0]->type->elem;
        unsigned nd = e->u.call.delegates, k;
        int32_t obj;
        Addr a;
        params = ft->fparams;
        retslots = ft->ret->slots;
        for (i = 0; i < e->u.call.nargs; i++) argslots += params[i]->slots;
        base = alloc_slots(C, argslots > retslots ? argslots : retslots);
        expr_into(C, e->u.call.args[0], base);
        {
            const ec_Expr *h = mem->u.member.x;
            for (k = nd; k > 0 && k <= 64; k--) {
                hops[k - 1] = h; /* hops[0] = x.d1, ..., hops[nd-1] = ...->dN */
                h = h->u.member.x;
            }
        }
        a.space = A_HEAP;
        a.own = 0;
        obj = base;
        for (k = 0; k < nd && k < 64; k++) {
            int32_t next = alloc_slots(C, 2);
            a.objr = obj;
            a.offr = obj + 1;
            a.base = (int32_t)st->fields[hops[k]->u.member.field].offset;
            set_pos(C, hops[k]);
            load_addr(C, &a, next, 2);
            st = hops[k]->type->elem;
            obj = next;
        }
        a.objr = obj;
        a.offr = obj + 1;
        a.base = (int32_t)st->fields[mem->u.member.field].offset;
        fr = alloc_slots(C, ft->slots);
        set_pos(C, mem);
        load_addr(C, &a, fr, ft->slots);
        off = base + (int32_t)params[0]->slots;
        for (i = 1; i < e->u.call.nargs; i++) {
            expr_into(C, e->u.call.args[i], off);
            off += (int32_t)params[i]->slots;
        }
        set_pos(C, e);
        EMIT(C, OP_CALLI, fr, base);
        if (dst >= 0) move(C, dst, base, retslots);
        return;
    }
    if (f) {
        params = f->params;
        retslots = f->type->slots;
    } else {
        /* call through a function pointer */
        const ec_Type *ft = e->u.call.callee->type;
        params = ft->fparams;
        retslots = ft->ret->slots;
        fr = expr_reg(C, e->u.call.callee);
    }
    for (i = 0; i < e->u.call.nargs; i++) argslots += params[i]->slots;
    base = alloc_slots(C, argslots > retslots ? argslots : retslots);
    off = base;
    for (i = 0; i < e->u.call.nargs; i++) {
        expr_into(C, e->u.call.args[i], off);
        off += (int32_t)params[i]->slots;
    }
    set_pos(C, e);
    if (f && f->host) EMIT(C, OP_HCALL, f->host - 1, base, base); /* result replaces the args */
    else if (f) EMIT(C, OP_CALL, func_ref(C, f), base);
    else EMIT(C, OP_CALLI, fr, base);
    if (dst >= 0) move(C, dst, base, retslots);
}

/* ---- statements -------------------------------------------------------------------------- */

static void stmt(Comp *C, ec_Stmt *s);

typedef EC_VEC(int32_t) RegionList;

static int32_t push_loop(Comp *C, const ec_Stmt *s) {
    LoopCtx l;
    memset(&l, 0, sizeof l);
    l.stmt = s;
    l.scope_depth = C->fs->scopes.count;
    EC_VEC_PUSH(C->A, &C->fs->loops, l, &C->err);
    return (int32_t)C->fs->loops.count - 1;
}

static void pop_loop(Comp *C, int32_t li, int32_t break_to, int32_t cont_to) {
    LoopCtx *l;
    if (C->err || li < 0 || (size_t)li >= C->fs->loops.count) return;
    l = &C->fs->loops.items[li];
    patch_all(C, &l->breaks, break_to);
    patch_all(C, &l->conts, cont_to);
    EC_VEC_FREE(C->A, &l->breaks);
    EC_VEC_FREE(C->A, &l->conts);
    C->fs->loops.count--;
}

/* Jump to target if cond is `when` (true or false). Returns the index of the
 * target operand, for patching. A comparison of scalars becomes one fused
 * instruction. */
static int32_t cond_jump(Comp *C, ec_Expr *cond, int when, int32_t target) {
    int32_t c;
    if (cond->kind == E_BINARY && !is_const_scalar(cond)) {
        ec_TokKind op = cond->u.binary.op;
        const ec_Type *t = cond->u.binary.optype;
        ec_Op cmp = arith_op(op);
        if ((cmp == OP_EQ || cmp == OP_NE || cmp == OP_LT || cmp == OP_LE || cmp == OP_GT ||
             cmp == OP_GE) &&
            t && t->kind != TY_STRUCT && t->kind != TY_PTR && t->kind != TY_FUNC) {
            ec_Expr *l = cond->u.binary.l, *r = cond->u.binary.r;
            int k = kind_of(t);
            int32_t a, b, imm;
            if (small_int_const(r, k, &imm)) {
                a = expr_reg(C, l);
                set_pos(C, cond);
                return EMIT(C, OP_JCMPI, cmp, a, imm, k, !when, target) + 5;
            }
            a = expr_reg(C, l);
            if (has_side_effects(r) && (l->kind == E_IDENT || l->kind == E_MEMBER)) {
                int32_t tmp = alloc_slots(C, l->type->slots);
                move(C, tmp, a, l->type->slots);
                a = tmp;
            }
            b = expr_reg(C, r);
            set_pos(C, cond);
            return EMIT(C, OP_JCMP, cmp, a, b, k, !when, target) + 5;
        }
    }
    c = expr_reg(C, cond);
    return EMIT(C, when ? OP_JT : OP_JF, c, target) + 1;
}

static int32_t cond_jump_false(Comp *C, ec_Expr *cond) {
    return cond_jump(C, cond, 0, 0);
}

/* Is e the constant true? */
static int const_true(const ec_Expr *e) {
    return e && is_const_scalar(e) && e->cv.kind == CV_BOOL && e->cv.bits != 0;
}

/* ---- scopes, defers and early exits ---- */

static void push_scope(Comp *C, int kind, const ec_Stmt *block, int32_t region) {
    Scope sc;
    sc.kind = kind;
    sc.block = block;
    sc.eslot = -1;
    sc.first = C->fs->defers.count;
    sc.n = 0;
    sc.region = region;
    EC_VEC_PUSH(C->A, &C->fs->scopes, sc, &C->err);
}

static void suspend_into(Comp *C, int32_t ri, RegionList *susp) {
    if (region_suspend(C, ri)) EC_VEC_PUSH(C->A, susp, ri, &C->err);
}

static void resume_all(Comp *C, RegionList *susp) {
    size_t i;
    for (i = 0; i < susp->count && !C->err; i++) region_resume(C, susp->items[i]);
    EC_VEC_FREE(C->A, susp);
}

/* Emit copies of scope si's defers with index >= from, last first. Each
 * defer's own region is suspended before its copy runs. */
static void run_defers(Comp *C, size_t si, size_t from, RegionList *susp) {
    size_t j;
    if (C->err) return;
    j = C->fs->scopes.items[si].n;
    while (j-- > from && !C->err) {
        DeferEnt d = C->fs->defers.items[C->fs->scopes.items[si].first + j];
        suspend_into(C, d.region, susp);
        stmt(C, d.body);
    }
}

/* Leave the scopes at index >= to (innermost first). */
static void exit_scopes(Comp *C, size_t to, RegionList *susp) {
    size_t i = C->fs->scopes.count;
    while (i-- > to && !C->err) {
        if (C->fs->scopes.items[i].kind == SC_TRY) suspend_into(C, C->fs->scopes.items[i].region, susp);
        else run_defers(C, i, 0, susp);
    }
}

/* Does leaving the scopes at index >= to run any code? */
static int exit_has_defers(const Comp *C, size_t to) {
    size_t i;
    for (i = to; i < C->fs->scopes.count; i++)
        if (C->fs->scopes.items[i].n) return 1;
    return 0;
}

/* End of a block: run its defers on the normal path, then emit one landing
 * pad per defer for errors raised while it was pending. Pad i runs defer i
 * with the regions of the earlier defers active, so they run as well when
 * the error propagates. */
static void end_block(Comp *C) {
    FuncState *fs = C->fs;
    Scope sc;
    size_t i, k;
    int32_t jend;
    RegionList none = {NULL, 0, 0};
    if (C->err || !fs->scopes.count) return;
    sc = fs->scopes.items[fs->scopes.count - 1];
    if (sc.n) {
        run_defers(C, fs->scopes.count - 1, 0, &none);
        EC_VEC_FREE(C->A, &none);
        jend = EMIT(C, OP_JMP, 0);
        for (i = sc.n; i-- > 0 && !C->err;) {
            DeferEnt d = fs->defers.items[sc.first + i];
            region_set_target(C, d.region);
            for (k = 0; k < i; k++) region_resume(C, fs->defers.items[sc.first + k].region);
            stmt(C, d.body);
            EMIT(C, OP_THROW, sc.eslot);
            for (k = 0; k < i && !C->err; k++)
                region_suspend(C, fs->defers.items[sc.first + k].region);
        }
        patch(C, jend, here(C));
    }
    if (C->err) return;
    fs->defers.count = sc.first;
    fs->scopes.count--;
}

static void block_stmt(Comp *C, ec_Stmt *s) {
    size_t i;
    push_scope(C, SC_BLOCK, s, -1);
    for (i = 0; i < s->u.block.count && !C->err; i++) stmt(C, s->u.block.items[i]);
    end_block(C);
}

static void defer_stmt(Comp *C, ec_Stmt *s) {
    FuncState *fs = C->fs;
    Scope *sc;
    DeferEnt d;
    if (C->err || !fs->scopes.count) return;
    sc = &fs->scopes.items[fs->scopes.count - 1];
    if (sc->kind != SC_BLOCK) return; /* the checker requires a braced block */
    if (sc->eslot < 0) sc->eslot = alloc_slots(C, 3);
    d.body = s->u.defer.body;
    d.region = region_new(C, sc->eslot, 0);
    EC_VEC_PUSH(C->A, &fs->defers, d, &C->err);
    if (!C->err) fs->scopes.items[fs->scopes.count - 1].n++;
}

static void try_stmt(Comp *C, ec_Stmt *s) {
    ec_Sym *v = s->u.try_.var.sym;
    int32_t e = alloc_slots(C, 3);
    int32_t ri = region_new(C, e, 1), jend;
    push_scope(C, SC_TRY, NULL, ri);
    stmt(C, s->u.try_.body);
    if (!C->err) C->fs->scopes.count--;
    region_suspend(C, ri);
    jend = EMIT(C, OP_JMP, 0);
    region_set_target(C, ri);
    if (v) {
        if (v->boxed) {
            int32_t box = alloc_slots(C, 1);
            new_box(C, v->type, box, e);
            v->slot = box;
        } else {
            v->slot = e;
        }
        add_local(C, v);
    }
    stmt(C, s->u.try_.handler);
    patch(C, jend, here(C));
}

static void goto_stmt(Comp *C, ec_Stmt *s) {
    const ec_Stmt *target = s->u.jump.target;
    RegionList susp = {NULL, 0, 0};
    size_t k = C->fs->scopes.count;
    GotoPatch g;
    if (!target) return;
    /* Leave every scope inside the label's block, then run the defers of
     * that block that were registered after the label. */
    while (k-- > 0) {
        const Scope *sc = &C->fs->scopes.items[k];
        if (sc->kind == SC_BLOCK && sc->block == target->label_block) break;
    }
    if (k == (size_t)-1) k = 0;
    exit_scopes(C, k + 1, &susp);
    if ((size_t)target->label_defers < C->fs->scopes.items[k].n)
        run_defers(C, k, (size_t)target->label_defers, &susp);
    C->fs->pos = s->span.start;
    g.at = EMIT(C, OP_JMP, 0);
    g.target = target;
    EC_VEC_PUSH(C->A, &C->fs->gotos, g, &C->err);
    resume_all(C, &susp);
}

/* ---- declarations and loops ---- */

static void decls(Comp *C, ec_Stmt *s) {
    size_t i;
    for (i = 0; i < s->u.decls.count; i++) {
        ec_VarDecl *v = &s->u.decls.items[i];
        const ec_Type *t = v->sym->type;
        int32_t slot = alloc_slots(C, v->sym->boxed ? 1 : t->slots);
        int32_t mark = C->fs->top;
        C->fs->pos = v->name_span.start;
        if (v->sym->boxed) {
            int32_t val = -1;
            if (v->init) {
                val = alloc_slots(C, t->slots);
                expr_into(C, v->init, val);
            }
            C->fs->pos = v->name_span.start;
            new_box(C, t, slot, val);
        } else if (v->init) {
            expr_into(C, v->init, slot);
        } else {
            zero_into(C, t, slot);
        }
        C->fs->top = mark;
        v->sym->slot = slot; /* visible only after its initializer */
        add_local(C, v->sym);
    }
}

/* Give boxed variables declared by `init` a fresh box holding their
 * current value (each loop iteration gets its own variable). */
static void rebox_vars(Comp *C, const ec_Stmt *init) {
    size_t i;
    if (!init || init->kind != S_DECLS) return;
    for (i = 0; i < init->u.decls.count; i++) {
        const ec_Sym *sym = init->u.decls.items[i].sym;
        int32_t mark = C->fs->top, tmp;
        uint32_t n;
        if (!sym || !sym->boxed) continue;
        n = sym->type->slots;
        tmp = alloc_slots(C, n);
        EMIT(C, OP_LDH, tmp, sym->slot, 0, -1, (int32_t)n);
        new_box(C, sym->type, sym->slot, tmp);
        C->fs->top = mark;
    }
}

static void foreach_stmt(Comp *C, ec_Stmt *s) {
    ec_VarDecl *v = &s->u.foreach.var;
    ec_Expr *it = s->u.foreach.iter;
    const ec_Type *itype = it->type;
    const ec_Type *vt = v->sym->type;
    const ec_Type *et = itype->kind == TY_STRING || itype->kind == TY_BYTES ? NULL
                        : itype->kind == TY_MAP                             ? itype->key
                                                                            : itype->elem;
    int32_t mark = C->fs->top;
    int32_t var = alloc_slots(C, vt->slots);
    int32_t box = v->sym->boxed ? alloc_slots(C, 1) : -1;
    int32_t top, jend, li, cont;
    int convert = et && kind_of(et) != kind_of(vt);

    v->sym->slot = box >= 0 ? box : var;
    C->fs->pos = s->span.start;

    if (itype->kind == TY_BYTES) {
        int32_t b = alloc_slots(C, 1), i = alloc_slots(C, 1), lim = alloc_slots(C, 1);
        int32_t c = alloc_slots(C, 1), one = alloc_slots(C, 1);
        int widen = kind_of(vt) != K_U8;
        int32_t elem = widen ? alloc_slots(C, 1) : var;
        expr_into(C, it, b);
        load_int(C, i, 0);
        load_int(C, one, 1);
        EMIT(C, OP_SLEN, lim, b);
        top = here(C);
        C->fs->pos = s->span.start;
        EMIT(C, OP_LT, c, i, lim, K_I64);
        jend = EMIT(C, OP_JF, c, 0) + 1;
        EMIT(C, OP_SIDX, elem, b, i, 1 | 2);
        if (widen) EMIT(C, OP_CONV, var, elem, K_U8, kind_of(vt));
        if (box >= 0) new_box(C, vt, box, var);
        add_local(C, v->sym);
        li = push_loop(C, s);
        stmt(C, s->u.foreach.body);
        cont = here(C);
        EMIT(C, OP_ADD, i, i, one, K_I64);
        EMIT(C, OP_JMP, top);
        pop_loop(C, li, here(C), cont);
        patch(C, jend, here(C));
        C->fs->top = mark;
        return;
    }
    if (itype->kind == TY_MAP) {
        /* Keys in insertion order; MNEXT throws if keys were added or removed. */
        int32_t m = alloc_slots(C, 1), st = alloc_slots(C, 2);
        int32_t key = convert ? alloc_slots(C, 1) : var;
        expr_into(C, it, m);
        EMIT(C, OP_MITER, st, m);
        top = here(C);
        C->fs->pos = s->span.start;
        jend = EMIT(C, OP_MNEXT, key, m, st, 0) + 3;
        if (convert) EMIT(C, OP_CONV, var, key, kind_of(et), kind_of(vt));
        if (box >= 0) new_box(C, vt, box, var);
        add_local(C, v->sym);
        li = push_loop(C, s);
        stmt(C, s->u.foreach.body);
        cont = here(C);
        EMIT(C, OP_JMP, top);
        pop_loop(C, li, here(C), cont);
        patch(C, jend, here(C));
        C->fs->top = mark;
        return;
    }
    if (itype->kind == TY_STRING) {
        int32_t str = alloc_slots(C, 1), pos = alloc_slots(C, 1);
        expr_into(C, it, str);
        load_int(C, pos, 0);
        top = here(C);
        jend = EMIT(C, OP_SNEXT, var, str, pos, 0) + 3;
        if (box >= 0) new_box(C, vt, box, var);
        add_local(C, v->sym);
        li = push_loop(C, s);
        stmt(C, s->u.foreach.body);
        cont = here(C);
        EMIT(C, OP_JMP, top);
        pop_loop(C, li, here(C), cont);
        patch(C, jend, here(C));
        C->fs->top = mark;
        return;
    }

    {
        int32_t i = alloc_slots(C, 1), lim = alloc_slots(C, 1), c = alloc_slots(C, 1);
        int32_t one = alloc_slots(C, 1), off = alloc_slots(C, 1);
        int32_t elem = convert ? alloc_slots(C, et->slots) : var;
        Addr a;
        int32_t obj = -1, sl = -1;
        memset(&a, 0, sizeof a);
        if (itype->kind == TY_DYNARRAY) {
            obj = alloc_slots(C, 1);
            expr_into(C, it, obj);
        } else if (itype->kind == TY_SLICE) {
            sl = alloc_slots(C, 3);
            expr_into(C, it, sl);
            EMIT(C, OP_MOV, lim, sl + 2);
        } else {
            addr_of(C, it, &a);
            load_int(C, lim, (int64_t)itype->len);
        }
        load_int(C, i, 0);
        load_int(C, one, 1);
        top = here(C);
        C->fs->pos = s->span.start;
        if (obj >= 0) EMIT(C, OP_DLEN, lim, obj);
        EMIT(C, OP_LT, c, i, lim, K_I64);
        jend = EMIT(C, OP_JF, c, 0) + 1;
        if (obj >= 0) {
            EMIT(C, OP_DIDX, off, obj, i, (int32_t)et->slots, 1);
            EMIT(C, OP_LDH, elem, obj, 0, off, (int32_t)et->slots);
        } else if (sl >= 0) {
            EMIT(C, OP_SIDXS, off, sl, i, (int32_t)et->slots, 1);
            EMIT(C, OP_LDH, elem, sl, 0, off, (int32_t)et->slots);
        } else {
            Addr ea = a;
            if (a.offr >= 0) {
                EMIT(C, OP_MOV, off, a.offr);
                EMIT(C, OP_IDX, off, i, (int32_t)itype->len, (int32_t)et->slots, 1, 1);
            } else {
                EMIT(C, OP_IDX, off, i, (int32_t)itype->len, (int32_t)et->slots, 1, 0);
            }
            ea.offr = off;
            load_addr(C, &ea, elem, et->slots);
        }
        if (convert) EMIT(C, OP_CONV, var, elem, kind_of(et), kind_of(vt));
        if (box >= 0) new_box(C, vt, box, var);
        add_local(C, v->sym);
        li = push_loop(C, s);
        stmt(C, s->u.foreach.body);
        cont = here(C);
        EMIT(C, OP_ADD, i, i, one, K_I64);
        EMIT(C, OP_JMP, top);
        pop_loop(C, li, here(C), cont);
        patch(C, jend, here(C));
    }
    C->fs->top = mark;
}

static void switch_stmt(Comp *C, ec_Stmt *s) {
    ec_Expr *subj_e = s->u.switch_.subject;
    size_t nc = s->u.switch_.nclauses, i, j;
    int32_t subj = expr_reg(C, subj_e);
    int k = kind_of(subj_e->type);
    int32_t lab = alloc_slots(C, 1), c = alloc_slots(C, 1);
    PatchList *to_body;
    int32_t default_jump, li;
    int has_default = 0;

    to_body = (PatchList *)ec_mem_alloc_array(C->A, nc ? nc : 1, sizeof *to_body);
    if (!to_body) {
        C->err = 1;
        return;
    }
    memset(to_body, 0, (nc ? nc : 1) * sizeof *to_body);

    for (i = 0; i < nc; i++) {
        ec_SwitchClause *cl = &s->u.switch_.clauses[i];
        if (cl->is_default) has_default = 1;
        for (j = 0; j < cl->nlabels; j++) {
            int32_t at;
            C->fs->pos = cl->labels[j]->span.start;
            load_const(C, cl->labels[j], lab);
            EMIT(C, OP_EQ, c, subj, lab, k);
            at = EMIT(C, OP_JT, c, 0) + 1;
            EC_VEC_PUSH(C->A, &to_body[i], at, &C->err);
        }
    }
    default_jump = EMIT(C, OP_JMP, 0);
    li = push_loop(C, s);
    for (i = 0; i < nc; i++) {
        ec_SwitchClause *cl = &s->u.switch_.clauses[i];
        int32_t mark = C->fs->top;
        patch_all(C, &to_body[i], here(C));
        if (cl->is_default) patch(C, default_jump, here(C));
        for (j = 0; j < cl->nbody; j++) stmt(C, cl->body[j]);
        C->fs->top = mark;
        /* Later clauses are entered directly: this one's variables end here. */
        if (C->debug) close_locals(C, mark);
        EC_VEC_FREE(C->A, &to_body[i]);
    }
    if (!has_default) patch(C, default_jump, here(C));
    /* continue inside a switch targets the enclosing loop: the checker
     * resolved it to the loop statement, so no continue patches land here. */
    pop_loop(C, li, here(C), here(C));
    ec_mem_free(C->A, to_body, (nc ? nc : 1) * sizeof *to_body);
}

static int32_t find_loop(Comp *C, const ec_Stmt *target) {
    size_t i = C->fs->loops.count;
    while (i-- > 0)
        if (C->fs->loops.items[i].stmt == target) return (int32_t)i;
    return -1;
}

static void return_stmt(Comp *C, ec_Stmt *s) {
    RegionList susp = {NULL, 0, 0};
    int32_t r = 0, n = 0;
    if (s->u.ret.value) {
        ec_Expr *v = s->u.ret.value;
        n = (int32_t)v->type->slots;
        if (exit_has_defers(C, 0)) {
            /* The value is computed before the defers run. */
            r = alloc_slots(C, (uint32_t)n);
            expr_into(C, v, r);
        } else {
            r = expr_reg(C, v);
        }
    }
    exit_scopes(C, 0, &susp);
    C->fs->pos = s->span.start;
    EMIT(C, OP_RET, r, n);
    resume_all(C, &susp);
}

static void record_label(Comp *C, const ec_Stmt *s) {
    if (ec_ptrmap_put(&C->fs->labels, s, (void *)(uintptr_t)(here(C) + 1)) != 0) C->err = 1;
}

static void stmt(Comp *C, ec_Stmt *s) {
    int32_t mark, li, top, jf, cont;
    if (!s || C->err || C->too_large) return;
    C->fs->pos = s->span.start;
    mark = C->fs->top;
    if (s->label) record_label(C, s);
    switch (s->kind) {
    case S_EMPTY: case S_FALLTHROUGH:
        break;
    case S_BLOCK:
        block_stmt(C, s);
        break;
    case S_DECLS:
        decls(C, s);
        return; /* keep the variables' slots */
    case S_DEFER:
        defer_stmt(C, s);
        return; /* keep the landing pads' error slots */
    case S_TRY:
        try_stmt(C, s);
        break;
    case S_THROW: {
        int32_t r = expr_reg(C, s->u.throw_.value);
        C->fs->pos = s->span.start;
        EMIT(C, OP_THROW, r);
        break;
    }
    case S_GOTO:
        goto_stmt(C, s);
        break;
    case S_EXPR:
        expr_discard(C, s->u.expr.e);
        break;
    case S_IF:
        jf = cond_jump_false(C, s->u.if_.cond);
        C->fs->top = mark;
        stmt(C, s->u.if_.then_s);
        if (s->u.if_.else_s) {
            int32_t jend = EMIT(C, OP_JMP, 0);
            patch(C, jf, here(C));
            stmt(C, s->u.if_.else_s);
            patch(C, jend, here(C));
        } else {
            patch(C, jf, here(C));
        }
        break;
    case S_WHILE: {
        /* The condition is tested at the bottom: one jump per iteration. */
        int forever = const_true(s->u.while_.cond);
        int32_t jcond = forever ? -1 : EMIT(C, OP_JMP, 0);
        top = here(C);
        li = push_loop(C, s);
        stmt(C, s->u.while_.body);
        cont = here(C);
        C->fs->pos = s->span.start;
        if (forever) {
            EMIT(C, OP_JMP, top);
        } else {
            patch(C, jcond, cont);
            cond_jump(C, s->u.while_.cond, 1, top);
            C->fs->top = mark;
        }
        pop_loop(C, li, here(C), cont);
        break;
    }
    case S_DO: {
        int32_t c;
        top = here(C);
        li = push_loop(C, s);
        stmt(C, s->u.while_.body);
        cont = here(C);
        set_pos(C, s->u.while_.cond);
        c = expr_reg(C, s->u.while_.cond);
        EMIT(C, OP_JT, c, top);
        pop_loop(C, li, here(C), cont);
        break;
    }
    case S_FOR:
        if (s->u.for_.init) stmt(C, s->u.for_.init);
        {
            /* As while: the condition is tested at the bottom. */
            int32_t inner = C->fs->top;
            int test = s->u.for_.cond && !const_true(s->u.for_.cond);
            int32_t jcond = test ? EMIT(C, OP_JMP, 0) : -1;
            top = here(C);
            li = push_loop(C, s);
            stmt(C, s->u.for_.body);
            cont = here(C);
            C->fs->pos = s->span.start;
            rebox_vars(C, s->u.for_.init);
            if (s->u.for_.step) {
                set_pos(C, s->u.for_.step);
                expr_discard(C, s->u.for_.step);
                C->fs->top = inner;
            }
            C->fs->pos = s->span.start;
            if (test) {
                patch(C, jcond, here(C));
                cond_jump(C, s->u.for_.cond, 1, top);
                C->fs->top = inner;
            } else {
                EMIT(C, OP_JMP, top);
            }
            pop_loop(C, li, here(C), cont);
        }
        break;
    case S_FOREACH:
        foreach_stmt(C, s);
        break;
    case S_SWITCH:
        switch_stmt(C, s);
        break;
    case S_BREAK: case S_CONTINUE: {
        int32_t l = find_loop(C, s->u.jump.target), at;
        RegionList susp = {NULL, 0, 0};
        if (l >= 0) exit_scopes(C, C->fs->loops.items[l].scope_depth, &susp);
        C->fs->pos = s->span.start;
        at = EMIT(C, OP_JMP, 0);
        if (l >= 0 && !C->err) {
            LoopCtx *lc = &C->fs->loops.items[l];
            if (s->kind == S_BREAK) EC_VEC_PUSH(C->A, &lc->breaks, at, &C->err);
            else EC_VEC_PUSH(C->A, &lc->conts, at, &C->err);
        }
        resume_all(C, &susp);
        break;
    }
    case S_RETURN:
        return_stmt(C, s);
        break;
    }
    C->fs->top = mark;
    if (C->debug) close_locals(C, mark);
}

/* ---- functions and module ------------------------------------------------------------------ */

static void fs_init(Comp *C, FuncState *fs) {
    memset(fs, 0, sizeof *fs);
    ec_ptrmap_init(&fs->labels, C->A);
}

static void fs_free(Comp *C, FuncState *fs) {
    size_t i;
    for (i = 0; i < fs->loops.count; i++) {
        EC_VEC_FREE(C->A, &fs->loops.items[i].breaks);
        EC_VEC_FREE(C->A, &fs->loops.items[i].conts);
    }
    EC_VEC_FREE(C->A, &fs->code);
    EC_VEC_FREE(C->A, &fs->lines);
    EC_VEC_FREE(C->A, &fs->cols);
    EC_VEC_FREE(C->A, &fs->loops);
    EC_VEC_FREE(C->A, &fs->scopes);
    EC_VEC_FREE(C->A, &fs->defers);
    EC_VEC_FREE(C->A, &fs->regions);
    EC_VEC_FREE(C->A, &fs->handlers);
    EC_VEC_FREE(C->A, &fs->gotos);
    EC_VEC_FREE(C->A, &fs->locals);
    ec_ptrmap_free(&fs->labels);
}

static void resolve_gotos(Comp *C, FuncState *fs) {
    size_t i;
    for (i = 0; i < fs->gotos.count && !C->err; i++) {
        void *v = ec_ptrmap_get(&fs->labels, fs->gotos.items[i].target);
        if (v) patch(C, fs->gotos.items[i].at, (int32_t)((uintptr_t)v - 1));
    }
}

static void finish_func(Comp *C, FuncState *fs, ec_Func *f, const char *name, uint32_t params,
                        uint32_t rets) {
    ec_Arena *ar = &C->M->arena;
    size_t i;
    resolve_gotos(C, fs);
    f->mod = C->M;
    f->name = ec_arena_strndup(ar, name, strlen(name));
    f->ncode = (uint32_t)fs->code.count;
    f->code = (int32_t *)ec_arena_dup(ar, fs->code.items, fs->code.count * sizeof(int32_t));
    f->lines = (uint32_t *)ec_arena_dup(ar, fs->lines.items, fs->lines.count * sizeof(uint32_t));
    f->cols = (uint32_t *)ec_arena_dup(ar, fs->cols.items, fs->cols.count * sizeof(uint32_t));
    f->param_slots = params;
    f->ret_slots = rets;
    f->frame_size = (uint32_t)fs->max;
    if (f->frame_size < rets) f->frame_size = rets;
    if (f->frame_size < params) f->frame_size = params;
    f->nhandlers = (uint32_t)fs->handlers.count;
    f->handlers = NULL;
    if (fs->handlers.count && !C->err) {
        f->handlers = (ec_Handler *)ec_arena_dup(ar, fs->handlers.items,
                                                 fs->handlers.count * sizeof *fs->handlers.items);
        if (!f->handlers) C->err = 1;
        for (i = 0; f->handlers && i < f->nhandlers; i++) {
            const Region *r = &fs->regions.items[f->handlers[i].target];
            f->handlers[i].target = (uint32_t)r->target;
        }
    }
    f->nlocals = 0;
    f->locals = NULL;
    if (fs->locals.count && !C->err) {
        for (i = 0; i < fs->locals.count; i++)
            if (fs->locals.items[i].end == OPEN) fs->locals.items[i].end = f->ncode;
        f->locals = (ec_LocalVar *)ec_arena_dup(ar, fs->locals.items,
                                                fs->locals.count * sizeof *fs->locals.items);
        if (!f->locals) C->err = 1;
        f->nlocals = (uint32_t)fs->locals.count;
    }
    if (!f->name || !f->code || !f->lines || !f->cols) C->err = 1;
}

/* The function's exchange signature (compile/xsig.h), or NULL if it cannot
 * be called from C. */
static const char *host_sig(Comp *C, const ec_Sym *s) {
    int oom = 0;
    char *sig = ec_xsig_build(C->A, s->type, s->params, s->nparams, &oom), *copy;
    if (!sig) {
        if (oom) C->err = 1;
        return NULL;
    }
    copy = ec_arena_strndup(&C->M->arena, sig, strlen(sig));
    ec_mem_free_str(C->A, sig);
    if (!copy) C->err = 1;
    return copy;
}

static void compile_function(Comp *C, const ec_Decl *d, ec_Func *f) {
    FuncState fs;
    const ec_Sym *s = d->sym;
    uint32_t params = 0;
    size_t i;
    fs_init(C, &fs);
    C->fs = &fs;
    fs.pos = d->span.start;
    for (i = 0; i < d->u.func.nparams; i++) {
        ec_Param *p = &d->u.func.params[i];
        p->sym->slot = (int32_t)params;
        params += p->sym->type->slots;
    }
    fs.top = fs.max = (int32_t)params;
    /* Parameters whose address is taken move to the heap on entry. */
    for (i = 0; i < d->u.func.nparams; i++) {
        ec_Sym *ps = d->u.func.params[i].sym;
        if (ps->boxed) {
            int32_t box = alloc_slots(C, 1);
            fs.pos = d->u.func.params[i].name_span.start;
            new_box(C, ps->type, box, ps->slot);
            ps->slot = box;
        }
    }
    for (i = 0; i < d->u.func.nparams; i++) add_local(C, d->u.func.params[i].sym);
    stmt(C, d->u.func.body);
    fs.pos = d->u.func.body->span.end;
    if (s->type->kind == TY_VOID) EMIT(C, OP_RET, 0, 0);
    else EMIT(C, OP_TRAP, string_index(C, "missing return", 14));
    finish_func(C, &fs, f, d->name, params, s->type->slots);
    f->is_export = d->is_export;
    f->sig = host_sig(C, s);
    fs_free(C, &fs);
    C->fs = NULL;
}

/* The global initializers and top-level statements of a file, in textual
 * order. */
static void init_globals(Comp *C, const ec_Ast *ast) {
    FuncState *fsp = C->fs;
    size_t i;
    for (i = 0; i < ast->ndecls; i++) {
        const ec_Decl *d = ast->decls[i];
        const ec_Sym *s = d->sym;
        int32_t mark = fsp->top, r;
        if (d->kind == D_STMT) {
            stmt(C, d->u.stmt);
            fsp->top = mark;
            continue;
        }
        if (d->kind == D_STRUCT && s && s->type && s->type->kind == TY_STRUCT) {
            /* Member defaults run at the struct's position (spec 3.8.1). */
            const ec_Type *t = s->type;
            size_t k;
            for (k = 0; k < t->nfields; k++) {
                const ec_Field *f = &t->fields[k];
                if (f->dslot < 0) continue;
                fsp->pos = f->span.start;
                r = alloc_slots(C, f->type->slots);
                expr_into(C, f->fdecl->init, r);
                EMIT(C, OP_DEFSET, f->dslot, r, (int32_t)f->type->slots);
                fsp->top = mark;
            }
            continue;
        }
        if (d->kind != D_VAR || !s) continue;
        fsp->pos = d->name_span.start;
        if (d->u.var.init) {
            r = alloc_slots(C, s->type->slots);
            expr_into(C, d->u.var.init, r);
        } else if (needs_init(s->type)) {
            r = alloc_slots(C, s->type->slots);
            zero_into(C, s->type, r);
        } else {
            continue;
        }
        EMIT(C, OP_GST, s->slot, r, (int32_t)s->type->slots);
        fsp->top = mark;
    }
}

/* The module's global initializers: the host's globals (every module has
 * its own copy), then its own in textual order. */
static void compile_init(Comp *C, ec_Func *f) {
    FuncState fs;
    fs_init(C, &fs);
    C->fs = &fs;
    emitv(C, OP_INIT, NULL);
    if (C->host) init_globals(C, C->host);
    init_globals(C, C->ast);
    EMIT(C, OP_RET, 0, 0);
    finish_func(C, &fs, f, EC_INIT_FUNC_NAME, 0, 0);
    fs_free(C, &fs);
    C->fs = NULL;
}

void ec_module_free(ec_State *S, ec_Module *m) {
    uint32_t i;
    if (!m) return;
    for (i = 0; i < m->nstrings; i++) {
        if (m->strings[i]) m->strings[i]->obj.pinned = 0;
    }
    ec_arena_free(&m->arena);
    ec_mem_free(&S->alloc, m, sizeof *m);
}

/* Number the globals of the host declarations (the first slots of every
 * module); returns how many slots they take. */
static uint32_t host_slots(const ec_Ast *host) {
    uint32_t n = 0;
    size_t i;
    if (!host) return 0;
    for (i = 0; i < host->ndecls; i++) {
        ec_Decl *d = host->decls[i];
        if (d->kind == D_VAR && d->sym) {
            d->sym->slot = (int32_t)n;
            n += d->sym->type->slots;
        }
    }
    return n;
}

/* Assign function indices and global slots (globals start after the host's
 * `first` slots). The numbering depends only on the file's declarations, so
 * a file compiled by an earlier load gets the same numbers again. */
static void number_decls(const ec_Ast *ast, uint32_t first, uint32_t *nfuncs, uint32_t *nglobals,
                         int32_t *main_index) {
    size_t i;
    *nfuncs = 0;
    *nglobals = first;
    *main_index = -1;
    for (i = 0; i < ast->ndecls; i++) {
        ec_Decl *d = ast->decls[i];
        if (!d->sym) continue;
        if (d->kind == D_FUNC) {
            if (d->is_host) continue; /* native functions are called with OP_HCALL */
            d->sym->index = (int32_t)(*nfuncs)++;
            if (strcmp(d->name, "main") == 0) *main_index = d->sym->index;
        } else if (d->kind == D_VAR) {
            d->sym->slot = (int32_t)*nglobals;
            *nglobals += d->sym->type->slots;
        }
    }
    /* Then the hidden globals holding `= expr` member defaults (spec 3.8.1),
     * in textual order: OP_DEFSET marks them computed in this order. */
    for (i = 0; i < ast->ndecls; i++) {
        ec_Decl *d = ast->decls[i];
        ec_Type *t;
        size_t k;
        if (d->kind != D_STRUCT || !d->sym || !d->sym->type) continue;
        t = d->sym->type;
        if (t->kind != TY_STRUCT || !t->fields) continue;
        for (k = 0; k < t->nfields; k++) {
            ec_Field *f = &t->fields[k];
            if (!f->has_default || !f->fdecl || !f->fdecl->init) continue;
            f->dslot = (int32_t)*nglobals;
            *nglobals += f->type->slots;
        }
    }
}

/* Create the module of a new file, with its functions numbered and
 * allocated (so other files can refer to them before it is compiled). */
static ec_Module *new_module(ec_State *S, const ec_Ast *ast, uint32_t hslots, const char *src,
                             size_t srclen) {
    uint32_t nfuncs, nglobals;
    ec_Module *M = (ec_Module *)ec_mem_alloc(&S->alloc, sizeof *M);
    if (!M) return NULL;
    memset(M, 0, sizeof *M);
    ec_arena_init(&M->arena, &S->alloc);
    number_decls(ast, hslots, &nfuncs, &nglobals, &M->main_index);
    M->file = ec_arena_strndup(&M->arena, ast->file, strlen(ast->file));
    M->src = ec_arena_strndup(&M->arena, src ? src : "", src ? srclen : 0);
    M->srclen = src ? srclen : 0;
    M->host_slots = hslots;
    M->layered = ast->layered;
    M->nfuncs = nfuncs + 1;
    M->init_index = (int32_t)nfuncs;
    M->nglobals = nglobals;
    M->funcs = (ec_Func *)ec_arena_alloc(&M->arena, M->nfuncs * sizeof *M->funcs);
    if (M->funcs) memset(M->funcs, 0, M->nfuncs * sizeof *M->funcs);
    if (!M->funcs || !M->file || !M->src) {
        ec_module_free(S, M);
        return NULL;
    }
    return M;
}

/* Build the module's table of functions by name (module.h), once their
 * names are set. Allocated in its arena: on failure arena.oom is set. */
static void index_funcs(ec_Module *M) {
    uint32_t cap = 8, i;
    while (cap < 2 * M->nfuncs) cap *= 2; /* load factor at most 1/2 */
    M->func_table = (uint32_t *)ec_arena_alloc(&M->arena, cap * sizeof *M->func_table);
    if (!M->func_table) return;
    M->func_cap = cap;
    for (i = 0; i < M->nfuncs; i++) {
        const char *name = M->funcs[i].name;
        uint32_t j;
        if ((int32_t)i == M->init_index || !name) continue;
        j = ec_hash_bytes(name, strlen(name)) & (cap - 1);
        while (M->func_table[j]) j = (j + 1) & (cap - 1);
        M->func_table[j] = i + 1;
    }
}

int32_t ec_module_find_func(const ec_Module *m, const char *name) {
    uint32_t j, cap = m->func_cap;
    if (!cap) return -1;
    j = ec_hash_bytes(name, strlen(name)) & (cap - 1);
    while (m->func_table[j]) {
        uint32_t fi = m->func_table[j] - 1;
        if (strcmp(m->funcs[fi].name, name) == 0) return (int32_t)fi;
        j = (j + 1) & (cap - 1);
    }
    return -1;
}

/* Compile the bodies of a new file's module. Returns 0, or -1 on failure. */
static int compile_module(ec_State *S, const ec_Ast *host, ec_Ast **files, int unit,
                          ec_Module **mods) {
    const ec_Ast *ast = files[unit];
    ec_Module *M = mods[unit];
    Comp C;
    uint32_t fi = 0, i;
    int32_t glay = 0;
    size_t k;
    int ok;

    memset(&C, 0, sizeof C);
    C.S = S;
    C.A = &S->alloc;
    C.M = M;
    C.ast = ast;
    C.host = host;
    C.unit = unit;
    C.mods = mods;
    ec_ptrmap_init(&C.layout_of, C.A);
    ec_ptrmap_init(&C.enum_of, C.A);
    ec_ptrmap_init(&C.fref_of, C.A);
    ec_ptrmap_init(&C.gmod_of, C.A);
    ec_ptrmap_init(&C.desc_of, C.A);
    ec_ptrmap_init(&C.map_of, C.A);
    C.debug = S->debug_info;

    /* Its own functions come first in the function table. */
    for (i = 0; i < M->nfuncs; i++) EC_VEC_PUSH(C.A, &C.fref, &M->funcs[i], &C.err);

    /* The layout of the globals object, for the collector. */
    {
        SlotVec slots = {NULL, 0, 0};
        glay = reserve_layout(&C);
        for (k = 0; host && k < host->ndecls && !C.err; k++) {
            const ec_Decl *d = host->decls[k];
            if (d->kind == D_VAR && d->sym) flatten(&C, d->sym->type, &slots);
        }
        for (k = 0; k < ast->ndecls && !C.err; k++) {
            const ec_Decl *d = ast->decls[k];
            if (d->kind == D_VAR && d->sym) flatten(&C, d->sym->type, &slots);
        }
        /* the member defaults, numbered as in number_decls */
        for (k = 0; k < ast->ndecls && !C.err; k++) {
            const ec_Decl *d = ast->decls[k];
            const ec_Type *t;
            size_t j;
            if (d->kind != D_STRUCT || !d->sym || !d->sym->type) continue;
            t = d->sym->type;
            if (t->kind != TY_STRUCT || !t->fields) continue;
            for (j = 0; j < t->nfields; j++)
                if (t->fields[j].dslot >= 0) flatten(&C, t->fields[j].type, &slots);
        }
        set_layout(&C, glay, &slots);
    }

    for (k = 0; k < ast->ndecls && !C.err; k++) {
        const ec_Decl *d = ast->decls[k];
        if (d->kind == D_FUNC && d->sym && !d->is_host) compile_function(&C, d, &M->funcs[fi++]);
    }
    if (!C.err) compile_init(&C, &M->funcs[M->init_index]);
    if (C.debug && !C.err) record_globals(&C, ast);
    if (!C.err) index_funcs(M);

    M->nstrings = (uint32_t)C.strings.count;
    M->strings = (ec_String **)ec_arena_dup(&M->arena, (void *)C.strings.items,
                                            C.strings.count * sizeof *C.strings.items);
    M->nlayouts = (uint32_t)C.layouts.count;
    M->layouts = (ec_Layout *)ec_arena_dup(&M->arena, C.layouts.items,
                                           C.layouts.count * sizeof *C.layouts.items);
    M->nenums = (uint32_t)C.enums.count;
    M->enums = (ec_EnumInfo *)ec_arena_dup(&M->arena, C.enums.items,
                                           C.enums.count * sizeof *C.enums.items);
    M->ncimages = (uint32_t)C.cimages.count;
    M->cimages = (ec_CImage *)ec_arena_dup(&M->arena, C.cimages.items,
                                           C.cimages.count * sizeof *C.cimages.items);
    M->nmaps = (uint32_t)C.maps.count;
    M->maps = (ec_MapInfo *)ec_arena_dup(&M->arena, C.maps.items,
                                         C.maps.count * sizeof *C.maps.items);
    M->nfmts = (uint32_t)C.fmts.count;
    M->fmts = (ec_Fmt *)ec_arena_dup(&M->arena, C.fmts.items, C.fmts.count * sizeof *C.fmts.items);
    M->nfref = (uint32_t)C.fref.count;
    M->fref = (const ec_Func **)ec_arena_dup(&M->arena, (void *)C.fref.items,
                                             C.fref.count * sizeof *C.fref.items);
    M->ngmods = (uint32_t)C.gmods.count;
    M->gmods = (ec_Module **)ec_arena_dup(&M->arena, (void *)C.gmods.items,
                                          C.gmods.count * sizeof *C.gmods.items);
    /* The files it imports are initialized before it. */
    if (ast->nimports) {
        M->deps = (ec_Module **)ec_arena_alloc(&M->arena, ast->nimports * sizeof *M->deps);
        if (M->deps) {
            for (k = 0; k < ast->nimports; k++) {
                int j;
                for (j = 0; files[j] != ast->imports[k]; j++) {
                }
                M->deps[M->ndeps++] = mods[j]; /* one per import, in order (api/load.c) */
            }
        }
    }
    if (M->arena.oom) C.err = 1;

    /* Globals live in one heap object so they can be pointed to. */
    if (!C.err && !C.too_large) {
        int too_big = 0;
        M->globals_layout = glay;
        M->gobj = ec_dyn_new_len(S, M->nglobals ? M->nglobals : 1, &M->layouts[glay], 1,
                                 &too_big);
        if (!M->gobj) C.err = 1;
        else M->globals = M->gobj->data;
    }

    EC_VEC_FREE(C.A, &C.strings);
    EC_VEC_FREE(C.A, &C.layouts);
    EC_VEC_FREE(C.A, &C.enums);
    EC_VEC_FREE(C.A, &C.cimages);
    EC_VEC_FREE(C.A, &C.maps);
    EC_VEC_FREE(C.A, &C.fmts);
    EC_VEC_FREE(C.A, &C.fref);
    EC_VEC_FREE(C.A, &C.gmods);
    ec_ptrmap_free(&C.layout_of);
    ec_ptrmap_free(&C.enum_of);
    ec_ptrmap_free(&C.fref_of);
    ec_ptrmap_free(&C.gmod_of);
    ec_ptrmap_free(&C.desc_of);
    ec_ptrmap_free(&C.map_of);

    ok = !C.err && !C.too_large;
    return ok ? 0 : -1;
}

int ec_compile(ec_State *S, const ec_Ast *host, ec_Ast **files, size_t nfiles,
               const char *const *srcs, const size_t *lens, ec_Module **mods) {
    uint32_t hslots = host_slots(host);
    size_t i;
    int ok = 1;

    for (i = 0; i < nfiles; i++) {
        const ec_Ast *ast = files[i];
        if (ast->reused) {
            /* Compiled by an earlier load: number its declarations as then. */
            ec_Module *m = (ec_Module *)ast->module;
            uint32_t nfuncs, nglobals;
            int32_t main_index;
            mods[i] = m;
            number_decls(ast, m->host_slots, &nfuncs, &nglobals, &main_index);
            if (nfuncs + 1 != m->nfuncs || nglobals != m->nglobals) {
                ec_diag_add(&S->diags, EC_SEV_ERROR, ast->file, 0, 0, 0, 0,
                            "internal error: '%s' no longer matches its compiled module",
                            ast->file);
                ok = 0;
            }
        } else {
            mods[i] = new_module(S, ast, hslots, srcs[i], lens[i]);
            if (!mods[i]) ok = 0;
        }
    }
    for (i = 0; i < nfiles && ok; i++) {
        if (!files[i]->reused && compile_module(S, host, files, (int)i, mods) != 0) ok = 0;
    }
    if (!ok) {
        for (i = 0; i < nfiles; i++) {
            if (mods[i] && !files[i]->reused) ec_module_free(S, mods[i]);
            mods[i] = NULL;
        }
        return -1;
    }
    return 0;
}
