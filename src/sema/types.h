/*
 * types.h - semantic types and symbols.
 */
#ifndef EC_SEMA_TYPES_H
#define EC_SEMA_TYPES_H

#include "front/ast.h"

#include <stddef.h>
#include <stdint.h>

typedef enum ec_TypeKind {
    TY_ERROR = 0,  /* poison: an error was already reported */
    TY_VOID, TY_BOOL,
    TY_I8, TY_I16, TY_I32, TY_I64,
    TY_U8, TY_U16, TY_U32, TY_U64,
    TY_F32, TY_F64,
    TY_CHAR, TY_STRING,
    TY_UNTYPED_INT, TY_UNTYPED_FLOAT, /* constants before they meet a type */
    TY_NULL,       /* the NULL literal before it meets a pointer type */
    TY_SBUF,       /* internal: StringBuilder's byte buffer reference */
    TY_BYTES,      /* Bytes: immutable bytes, represented as a string (docs/SERIALIZATION.md) */
    TY_ENUM, TY_STRUCT, TY_ARRAY, TY_DYNARRAY,
    TY_PTR,        /* T *: 2 slots (object, slot offset) */
    TY_SLICE,      /* T[]: 3 slots (object, slot offset, length) */
    TY_FUNC,       /* function pointer: 1 slot */
    TY_MAP,        /* V[K]: 1 slot, a reference to the map (docs/DEFERRED_FEATURES.md) */
    TY__BUILTIN_COUNT = TY_ENUM
} ec_TypeKind;

typedef struct ec_Field {
    const char *name;
    ec_Type    *type;
    uint32_t    offset; /* in slots */
    ec_Span     span;
    int         delegate; /* [[delegate]] pointer to a struct (spec 6.4) */
    /* Default value (spec 3.8.1): `= expr` or a member written with a body.
     * It is computed once, when the struct's file is initialized, into a
     * hidden global of that file (slot `dslot`, numbered by the compiler). */
    struct ec_FieldDecl *fdecl; /* NULL for built-in structs */
    int         has_default;
    int         dstate;   /* checker: 0 = unchecked, 1 = in progress, 2 = done */
    ec_Const    cv;       /* a scalar constant default (CV_NONE otherwise) */
    int32_t     dslot;
} ec_Field;

/* Largest value (in slots) any single type may occupy. */
#define EC_MAX_TYPE_SLOTS (1u << 20)

struct ec_Type {
    ec_TypeKind kind;
    const char *name;     /* builtins, structs, enums */
    uint32_t    slots;    /* number of 8-byte value slots */
    /* TY_ARRAY / TY_DYNARRAY / TY_PTR / TY_SLICE; TY_MAP: the value type */
    ec_Type    *elem;
    ec_Type    *key;      /* TY_MAP */
    int         cnst;     /* TY_PTR / TY_SLICE: the elements are read-only */
    /* TY_FUNC */
    ec_Type   **fparams;
    size_t      nfparams;
    ec_Type    *ret;
    uint32_t    len;      /* TY_ARRAY */
    /* TY_STRUCT */
    ec_Field   *fields;
    size_t      nfields;
    int         plain;    /* plain data: only numbers, bool, char, enums, and arrays and
                             structs of those (C-compatible layout, == defined) */
    int         has_dyn;  /* contains dynamic arrays or maps (zero value must allocate) */
    int         has_defaults; /* it or a struct it contains by value has default values */
    int         opaque;   /* host handle type: no values, only pointers (`File *`) */
    /* TY_ENUM */
    ec_Sym    **members;
    size_t      nmembers;
    /* TY_STRUCT / TY_ENUM resolution */
    int         state;    /* 0 = unresolved, 1 = in progress, 2 = done */
    const struct ec_Decl *decl;
};

typedef enum ec_SymKind {
    SYM_VAR, SYM_FUNC, SYM_TYPE, SYM_ENUM_MEMBER, SYM_BUILTIN
} ec_SymKind;

struct ec_Sym {
    ec_SymKind  kind;
    const char *name;
    ec_Span     span;
    ec_Type    *type;     /* variable/member type; function return type */
    int         is_global;
    int         is_const; /* read-only variable */
    int         boxed;    /* local whose address is taken: lives in a heap box */
    ec_Type    *fntype;   /* SYM_FUNC: its function pointer type (built on demand) */
    ec_Const    cv;       /* compile-time value of constants and enum members */
    const struct ec_Decl *decl;
    int         state;    /* globals: 0 = unresolved, 1 = in progress, 2 = done */
    int         from_host; /* declared by the host application */
    int         host;     /* SYM_FUNC: 1 + index of a native function registered by the host */
    int         unit;     /* top-level names: the file that declares it (-1: host, built-in) */
    int         exported; /* top-level names: marked `export` */
    /* A name exported by two imported files: a placeholder that reports the
     * ambiguity when used (sema/check.c). */
    const struct ec_Sym *ambig_a, *ambig_b;
    /* SYM_FUNC */
    ec_Type   **params;
    size_t      nparams;
    /* SYM_BUILTIN */
    ec_Builtin  builtin;
    int         native;   /* BI_NATIVE: index into the library function table */
    /* compiler */
    int32_t     slot;     /* local frame slot or global slot */
    int32_t     index;    /* function index */
};

/* ---- helpers ---------------------------------------------------------------- */

static inline int ec_ty_is_int(const ec_Type *t) {
    return t->kind >= TY_I8 && t->kind <= TY_U64;
}
static inline int ec_ty_is_signed(const ec_Type *t) {
    return t->kind >= TY_I8 && t->kind <= TY_I64;
}
static inline int ec_ty_is_unsigned(const ec_Type *t) {
    return t->kind >= TY_U8 && t->kind <= TY_U64;
}
static inline int ec_ty_is_float(const ec_Type *t) {
    return t->kind == TY_F32 || t->kind == TY_F64;
}
static inline int ec_ty_is_numeric(const ec_Type *t) {
    return ec_ty_is_int(t) || ec_ty_is_float(t);
}
static inline int ec_ty_is_untyped(const ec_Type *t) {
    return t->kind == TY_UNTYPED_INT || t->kind == TY_UNTYPED_FLOAT;
}
unsigned ec_ty_int_bits(const ec_Type *t);
int      ec_ty_equal(const ec_Type *a, const ec_Type *b);
/* Writes a user-facing type name such as "int", "Player" or "byte[4]". */
void     ec_ty_name(const ec_Type *t, char *buf, size_t n);

/* Integer range checks for a value held as raw 64 bits. `src_signed` says how
 * to interpret `bits`. */
int ec_int_fits(uint64_t bits, int src_signed, const ec_Type *to);

/* C size and alignment of a plain-data type (spec 3.8): declaration order and
 * natural alignment. Also the layout of to_bytes (docs/SERIALIZATION.md). */
void ec_ty_c_layout(const ec_Type *t, uint64_t *size, uint64_t *align);

/* Does a value of type t start from default values other than its zero value
 * (spec 3.8.1)? True for structs with default members, directly or in a
 * struct or fixed array they contain by value. */
static inline int ec_ty_has_defaults(const ec_Type *t) {
    while (t->kind == TY_ARRAY) t = t->elem;
    return t->kind == TY_STRUCT && t->has_defaults;
}

#endif /* EC_SEMA_TYPES_H */
