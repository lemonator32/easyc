/*
 * compile.c - bytecode generation.
 *
 * Register allocation is a simple stack: parameters and locals get fixed
 * slots for the lifetime of their scope, and temporaries are allocated above
 * them and released at the end of each statement.
 *
 * Values of composite types (structs, fixed arrays) occupy consecutive slots.
 * An lvalue is described by an Addr: a frame, global or heap (dynamic array)
 * location plus an optional register holding a bounds-checked dynamic offset.
 */
#include "compile/compile.h"

#include "api/state.h"
#include "compile/opcodes.h"
#include "core/ptrmap.h"
#include "core/vec.h"
#include "sema/types.h"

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
} Addr;

typedef EC_VEC(int32_t) PatchList;

typedef struct LoopCtx {
    const ec_Stmt *stmt;
    PatchList      breaks;
    PatchList      conts;
} LoopCtx;

typedef struct FuncState {
    EC_VEC(int32_t)  code;
    EC_VEC(uint32_t) lines;
    EC_VEC(uint32_t) cols;
    EC_VEC(LoopCtx)  loops;
    int32_t          top, max;
    ec_Pos           pos;
} FuncState;

typedef struct Comp {
    ec_State    *S;
    ec_Alloc    *A;
    ec_Module   *M;
    const ec_Ast *ast;
    FuncState   *fs;

    EC_VEC(ec_String *)  strings;
    EC_VEC(ec_Layout)    layouts;
    EC_VEC(ec_EnumInfo)  enums;
    EC_VEC(ec_Fmt)       fmts;
    ec_PtrMap            layout_of; /* ec_Type* -> index + 1 */
    ec_PtrMap            enum_of;   /* ec_Type* -> index + 1 */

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
    case TY_STRING: return K_STR;
    default: return K_REF;
    }
}

static int64_t enum_zero(const ec_Type *t) {
    size_t i;
    for (i = 0; i < t->nmembers; i++)
        if ((int64_t)t->members[i]->cv.bits == 0) return 0;
    return t->nmembers ? (int64_t)t->members[0]->cv.bits : 0;
}

/* Does the zero value need more than zeroed slots? */
static int needs_init(const ec_Type *t) {
    size_t i;
    switch (t->kind) {
    case TY_DYNARRAY: return 1;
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

static void flatten(Comp *C, const ec_Type *t, SlotVec *out) {
    ec_LayoutSlot s;
    size_t i;
    s.aux = 0;
    switch (t->kind) {
    case TY_STRUCT:
        for (i = 0; i < t->nfields; i++) flatten(C, t->fields[i].type, out);
        return;
    case TY_ARRAY:
        for (i = 0; i < t->len && !C->err; i++) flatten(C, t->elem, out);
        return;
    case TY_F32: s.kind = LK_F32; break;
    case TY_F64: s.kind = LK_F64; break;
    case TY_STRING: s.kind = LK_STR; break;
    case TY_DYNARRAY: s.kind = LK_DYN; s.aux = t->elem->slots; break;
    case TY_ENUM: s.kind = LK_ENUM; s.aux = (uint32_t)(int32_t)enum_zero(t); break;
    default: s.kind = LK_INT; break;
    }
    EC_VEC_PUSH(C->A, out, s, &C->err);
}

static int32_t layout_index(Comp *C, const ec_Type *t) {
    void *v = ec_ptrmap_get(&C->layout_of, t);
    SlotVec slots = {NULL, 0, 0};
    ec_Layout L;
    if (v) return (int32_t)((uintptr_t)v - 1);
    flatten(C, t, &slots);
    L.nslots = (uint32_t)slots.count;
    L.slots = (ec_LayoutSlot *)ec_arena_dup(&C->M->arena, slots.items,
                                            slots.count * sizeof *slots.items);
    EC_VEC_FREE(C->A, &slots);
    if (!L.slots && L.nslots) C->err = 1;
    EC_VEC_PUSH(C->A, &C->layouts, L, &C->err);
    if (ec_ptrmap_put(&C->layout_of, t, (void *)(uintptr_t)C->layouts.count) != 0) C->err = 1;
    return (int32_t)C->layouts.count - 1;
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

/* Compute the location of e. Non-lvalues are evaluated into a temporary. */
static void addr_of(Comp *C, ec_Expr *e, Addr *a) {
    a->offr = -1;
    a->objr = -1;
    switch (e->kind) {
    case E_IDENT: {
        ec_Sym *s = e->u.ident.sym;
        if (s && s->kind == SYM_VAR && !is_const_scalar(e)) {
            a->space = s->is_global ? A_GLOBAL : A_FRAME;
            a->base = s->slot;
            return;
        }
        break;
    }
    case E_MEMBER:
        if (e->u.member.field >= 0) {
            const ec_Type *st = e->u.member.x->type;
            addr_of(C, e->u.member.x, a);
            a->base += (int32_t)st->fields[e->u.member.field].offset;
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
                EMIT(C, OP_IDX, a->offr, idx, (int32_t)xt->len, (int32_t)xt->elem->slots, sgn, 0);
            } else {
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
            EMIT(C, OP_DIDX, a->offr, obj, idx, (int32_t)xt->elem->slots, sgn);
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
        EMIT(C, OP_NEWDYN, dst, (int32_t)t->elem->slots);
        for (i = 0; i < il->count; i++) {
            int32_t r = expr_reg(C, il->items[i].value);
            EMIT(C, OP_APUSH, dst, r);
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
    } else if (t->kind == TY_STRUCT && (op == OP_EQ || op == OP_NE)) {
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

static void conv_into(Comp *C, ec_Expr *x, const ec_Type *to, int32_t dst) {
    const ec_Type *from = x->type;
    int fk = kind_of(from), tk = kind_of(to);
    int32_t r;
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

static void assign_into(Comp *C, ec_Expr *e, int32_t dst) {
    ec_Expr *lhs = e->u.assign.lhs, *rhs = e->u.assign.rhs;
    const ec_Type *t = e->type;
    uint32_t n = t->slots;
    Addr a;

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
        if (!direct) load_addr(C, &a, cur, 1);
        r = expr_reg(C, rhs);
        set_pos(C, e);
        emit_binop(C, e->u.assign.op, t, rhs->type, cur, cur, r);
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
    case E_IDENT: case E_MEMBER: case E_INDEX: {
        const ec_Type *xt;
        if (e->kind == E_MEMBER && e->u.member.field < 0) {
            int32_t x = expr_reg(C, e->u.member.x);
            set_pos(C, e);
            xt = e->u.member.x->type;
            if (xt->kind == TY_STRING) EMIT(C, OP_SLEN, dst, x);
            else EMIT(C, OP_DLEN, dst, x);
            return;
        }
        if (e->kind == E_INDEX && e->u.index.x->type->kind == TY_STRING) {
            int32_t s = expr_reg(C, e->u.index.x);
            int32_t i = expr_reg(C, e->u.index.idx);
            set_pos(C, e);
            EMIT(C, OP_SIDX, dst, s, i, ec_ty_is_signed(e->u.index.idx->type));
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
        /* SUBSTR takes signed 64-bit bounds; unsigned bounds are converted
         * (with a range check) first. */
        int32_t str = expr_reg(C, e->u.slice.x);
        int32_t lo, hi;
        if (e->u.slice.lo) {
            lo = expr_reg(C, e->u.slice.lo);
            if (!ec_ty_is_signed(e->u.slice.lo->type)) {
                int32_t t = alloc_slots(C, 1);
                EMIT(C, OP_CONV, t, lo, kind_of(e->u.slice.lo->type), K_I64);
                lo = t;
            }
        } else {
            lo = alloc_slots(C, 1);
            load_int(C, lo, 0);
        }
        if (e->u.slice.hi) {
            hi = expr_reg(C, e->u.slice.hi);
            if (!ec_ty_is_signed(e->u.slice.hi->type)) {
                int32_t t = alloc_slots(C, 1);
                EMIT(C, OP_CONV, t, hi, kind_of(e->u.slice.hi->type), K_I64);
                hi = t;
            }
        } else {
            hi = alloc_slots(C, 1);
            EMIT(C, OP_SLEN, hi, str);
        }
        set_pos(C, e);
        EMIT(C, OP_SUBSTR, dst, str, lo, hi);
        return;
    }
    case E_UNARY: {
        int32_t x;
        if (e->u.unary.op == TK_PLUS) {
            expr_into(C, e->u.unary.x, dst);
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

static void builtin_into(Comp *C, ec_Expr *e, int32_t dst) {
    ec_Expr **args = e->u.call.args;
    size_t n = e->u.call.nargs, i;
    switch (e->u.call.builtin) {
    case BI_PRINT: {
        int32_t base = alloc_slots(C, (uint32_t)(n > 1 ? n - 1 : 1));
        int32_t fi = (int32_t)C->fmts.count;
        for (i = 1; i < n; i++) expr_into(C, args[i], base + (int32_t)(i - 1));
        copy_fmt(C, e->u.call.fmt, args);
        set_pos(C, e);
        EMIT(C, OP_PRINT, fi, base, (int32_t)(n - 1));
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
    uint32_t argslots = 0, retslots, i;
    int32_t base, off;
    if (e->u.call.builtin != BI_NONE) {
        builtin_into(C, e, dst);
        return;
    }
    for (i = 0; i < f->nparams; i++) argslots += f->params[i]->slots;
    retslots = f->type->slots;
    base = alloc_slots(C, argslots > retslots ? argslots : retslots);
    off = base;
    for (i = 0; i < e->u.call.nargs; i++) {
        expr_into(C, e->u.call.args[i], off);
        off += (int32_t)f->params[i]->slots;
    }
    set_pos(C, e);
    EMIT(C, OP_CALL, f->index, base);
    if (dst >= 0) move(C, dst, base, retslots);
}

/* ---- statements -------------------------------------------------------------------------- */

static void stmt(Comp *C, ec_Stmt *s);

static int32_t push_loop(Comp *C, const ec_Stmt *s) {
    LoopCtx l;
    memset(&l, 0, sizeof l);
    l.stmt = s;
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

static int32_t cond_jump_false(Comp *C, ec_Expr *cond) {
    int32_t c = expr_reg(C, cond);
    return EMIT(C, OP_JF, c, 0) + 1;
}

static void decls(Comp *C, ec_Stmt *s) {
    size_t i;
    for (i = 0; i < s->u.decls.count; i++) {
        ec_VarDecl *v = &s->u.decls.items[i];
        const ec_Type *t = v->sym->type;
        int32_t slot = alloc_slots(C, t->slots);
        int32_t mark = C->fs->top;
        C->fs->pos = v->name_span.start;
        if (v->init) expr_into(C, v->init, slot);
        else zero_into(C, t, slot);
        C->fs->top = mark;
        v->sym->slot = slot; /* visible only after its initializer */
    }
}

static void foreach_stmt(Comp *C, ec_Stmt *s) {
    ec_VarDecl *v = &s->u.foreach.var;
    ec_Expr *it = s->u.foreach.iter;
    const ec_Type *itype = it->type;
    const ec_Type *vt = v->sym->type;
    const ec_Type *et = itype->kind == TY_STRING ? NULL : itype->elem;
    int32_t mark = C->fs->top;
    int32_t var = alloc_slots(C, vt->slots);
    int32_t top, jend, li, cont;
    int convert = et && kind_of(et) != kind_of(vt);

    v->sym->slot = var;
    C->fs->pos = s->span.start;

    if (itype->kind == TY_STRING) {
        int32_t str = alloc_slots(C, 1), pos = alloc_slots(C, 1);
        expr_into(C, it, str);
        load_int(C, pos, 0);
        top = here(C);
        jend = EMIT(C, OP_SNEXT, var, str, pos, 0) + 3;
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
        int32_t obj = -1;
        if (itype->kind == TY_DYNARRAY) {
            obj = alloc_slots(C, 1);
            expr_into(C, it, obj);
        } else {
            addr_of(C, it, &a);
            load_int(C, lim, (int64_t)itype->len);
        }
        load_int(C, i, 0);
        load_int(C, one, 1);
        top = here(C);
        C->fs->pos = s->span.start;
        if (obj >= 0) EMIT(C, OP_DLEN, lim, obj);
        EMIT(C, OP_LT, c, i, lim, K_I32);
        jend = EMIT(C, OP_JF, c, 0) + 1;
        if (obj >= 0) {
            EMIT(C, OP_DIDX, off, obj, i, (int32_t)et->slots, 1);
            EMIT(C, OP_LDH, elem, obj, 0, off, (int32_t)et->slots);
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
        li = push_loop(C, s);
        stmt(C, s->u.foreach.body);
        cont = here(C);
        EMIT(C, OP_ADD, i, i, one, K_I32);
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
        EC_VEC_FREE(C->A, &to_body[i]);
    }
    if (!has_default) patch(C, default_jump, here(C));
    /* continue inside a switch targets the enclosing loop: the checker
     * resolved it to the loop statement, so no continue patches land here. */
    pop_loop(C, li, here(C), here(C));
    ec_mem_free(C->A, to_body, (nc ? nc : 1) * sizeof *to_body);
}

static LoopCtx *find_loop(Comp *C, const ec_Stmt *target) {
    size_t i = C->fs->loops.count;
    while (i-- > 0)
        if (C->fs->loops.items[i].stmt == target) return &C->fs->loops.items[i];
    return NULL;
}

static void stmt(Comp *C, ec_Stmt *s) {
    int32_t mark, li, top, jf, cont;
    size_t i;
    if (!s || C->err || C->too_large) return;
    C->fs->pos = s->span.start;
    mark = C->fs->top;
    switch (s->kind) {
    case S_EMPTY: case S_FALLTHROUGH:
        break;
    case S_BLOCK:
        for (i = 0; i < s->u.block.count; i++) stmt(C, s->u.block.items[i]);
        break;
    case S_DECLS:
        decls(C, s);
        return; /* keep the variables' slots */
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
    case S_WHILE:
        top = here(C);
        jf = cond_jump_false(C, s->u.while_.cond);
        C->fs->top = mark;
        li = push_loop(C, s);
        stmt(C, s->u.while_.body);
        C->fs->pos = s->span.start;
        EMIT(C, OP_JMP, top);
        pop_loop(C, li, here(C), top);
        patch(C, jf, here(C));
        break;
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
            int32_t inner = C->fs->top;
            top = here(C);
            jf = -1;
            if (s->u.for_.cond) jf = cond_jump_false(C, s->u.for_.cond);
            C->fs->top = inner;
            li = push_loop(C, s);
            stmt(C, s->u.for_.body);
            cont = here(C);
            if (s->u.for_.step) {
                set_pos(C, s->u.for_.step);
                expr_discard(C, s->u.for_.step);
                C->fs->top = inner;
            }
            C->fs->pos = s->span.start;
            EMIT(C, OP_JMP, top);
            pop_loop(C, li, here(C), cont);
            if (jf >= 0) patch(C, jf, here(C));
        }
        break;
    case S_FOREACH:
        foreach_stmt(C, s);
        break;
    case S_SWITCH:
        switch_stmt(C, s);
        break;
    case S_BREAK: case S_CONTINUE: {
        LoopCtx *l = find_loop(C, s->u.jump.target);
        int32_t at = EMIT(C, OP_JMP, 0);
        if (l) {
            if (s->kind == S_BREAK) EC_VEC_PUSH(C->A, &l->breaks, at, &C->err);
            else EC_VEC_PUSH(C->A, &l->conts, at, &C->err);
        }
        break;
    }
    case S_RETURN:
        if (s->u.ret.value) {
            int32_t r = expr_reg(C, s->u.ret.value);
            C->fs->pos = s->span.start;
            EMIT(C, OP_RET, r, (int32_t)s->u.ret.value->type->slots);
        } else {
            EMIT(C, OP_RET, 0, 0);
        }
        break;
    }
    C->fs->top = mark;
}

/* ---- functions and module ------------------------------------------------------------------ */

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
}

static void finish_func(Comp *C, FuncState *fs, ec_Func *f, const char *name, uint32_t params,
                        uint32_t rets) {
    ec_Arena *ar = &C->M->arena;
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
    if (!f->name || !f->code || !f->lines || !f->cols) C->err = 1;
}

static void compile_function(Comp *C, const ec_Decl *d, ec_Func *f) {
    FuncState fs;
    const ec_Sym *s = d->sym;
    uint32_t params = 0;
    size_t i;
    memset(&fs, 0, sizeof fs);
    C->fs = &fs;
    fs.pos = d->span.start;
    for (i = 0; i < d->u.func.nparams; i++) {
        ec_Param *p = &d->u.func.params[i];
        p->sym->slot = (int32_t)params;
        params += p->sym->type->slots;
    }
    fs.top = fs.max = (int32_t)params;
    for (i = 0; i < d->u.func.body->u.block.count; i++) stmt(C, d->u.func.body->u.block.items[i]);
    fs.pos = d->u.func.body->span.end;
    if (s->type->kind == TY_VOID) EMIT(C, OP_RET, 0, 0);
    else EMIT(C, OP_TRAP, string_index(C, "missing return", 14));
    finish_func(C, &fs, f, d->name, params, s->type->slots);
    fs_free(C, &fs);
    C->fs = NULL;
}

static void compile_init(Comp *C, ec_Func *f) {
    FuncState fs;
    size_t i;
    memset(&fs, 0, sizeof fs);
    C->fs = &fs;
    for (i = 0; i < C->ast->ndecls; i++) {
        const ec_Decl *d = C->ast->decls[i];
        const ec_Sym *s = d->sym;
        int32_t mark = fs.top, r;
        if (d->kind != D_VAR || !s) continue;
        fs.pos = d->name_span.start;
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
        fs.top = mark;
    }
    EMIT(C, OP_RET, 0, 0);
    finish_func(C, &fs, f, "<globals>", 0, 0);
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

int ec_compile(ec_State *S, const ec_Ast *ast, ec_Module **out) {
    Comp C;
    ec_Module *M;
    uint32_t nfuncs = 0, nglobals = 0, fi = 0;
    size_t i;
    int ok;

    *out = NULL;
    M = (ec_Module *)ec_mem_alloc(&S->alloc, sizeof *M);
    if (!M) return -1;
    memset(M, 0, sizeof *M);
    ec_arena_init(&M->arena, &S->alloc);
    M->main_index = -1;
    M->file = ec_arena_strndup(&M->arena, ast->file, strlen(ast->file));

    memset(&C, 0, sizeof C);
    C.S = S;
    C.A = &S->alloc;
    C.M = M;
    C.ast = ast;
    ec_ptrmap_init(&C.layout_of, C.A);
    ec_ptrmap_init(&C.enum_of, C.A);

    /* Assign function indices and global slots. */
    for (i = 0; i < ast->ndecls; i++) {
        ec_Decl *d = ast->decls[i];
        if (!d->sym) continue;
        if (d->kind == D_FUNC) {
            d->sym->index = (int32_t)nfuncs++;
            if (strcmp(d->name, "main") == 0) M->main_index = d->sym->index;
        } else if (d->kind == D_VAR) {
            d->sym->slot = (int32_t)nglobals;
            nglobals += d->sym->type->slots;
        }
    }
    M->nfuncs = nfuncs + 1;
    M->init_index = (int32_t)nfuncs;
    M->funcs = (ec_Func *)ec_arena_alloc(&M->arena, M->nfuncs * sizeof *M->funcs);
    M->nglobals = nglobals;
    M->globals = (ec_Value *)ec_arena_alloc(&M->arena, (nglobals ? nglobals : 1) * sizeof(ec_Value));
    if (!M->funcs || !M->globals || !M->file) C.err = 1;

    for (i = 0; i < ast->ndecls && !C.err; i++) {
        const ec_Decl *d = ast->decls[i];
        if (d->kind == D_FUNC && d->sym) compile_function(&C, d, &M->funcs[fi++]);
    }
    if (!C.err) compile_init(&C, &M->funcs[M->init_index]);

    M->nstrings = (uint32_t)C.strings.count;
    M->strings = (ec_String **)ec_arena_dup(&M->arena, (void *)C.strings.items,
                                            C.strings.count * sizeof *C.strings.items);
    M->nlayouts = (uint32_t)C.layouts.count;
    M->layouts = (ec_Layout *)ec_arena_dup(&M->arena, C.layouts.items,
                                           C.layouts.count * sizeof *C.layouts.items);
    M->nenums = (uint32_t)C.enums.count;
    M->enums = (ec_EnumInfo *)ec_arena_dup(&M->arena, C.enums.items,
                                           C.enums.count * sizeof *C.enums.items);
    M->nfmts = (uint32_t)C.fmts.count;
    M->fmts = (ec_Fmt *)ec_arena_dup(&M->arena, C.fmts.items, C.fmts.count * sizeof *C.fmts.items);
    if (M->arena.oom) C.err = 1;

    EC_VEC_FREE(C.A, &C.strings);
    EC_VEC_FREE(C.A, &C.layouts);
    EC_VEC_FREE(C.A, &C.enums);
    EC_VEC_FREE(C.A, &C.fmts);
    ec_ptrmap_free(&C.layout_of);
    ec_ptrmap_free(&C.enum_of);

    ok = !C.err && !C.too_large;
    if (!ok) {
        ec_module_free(S, M);
        return -1;
    }
    *out = M;
    return 0;
}
