/*
 * value.h - runtime values.
 *
 * Every value slot is 8 bytes and untagged: the compiler knows each slot's
 * type statically (plan 4.1). Integers are kept normalized to their type
 * (sign-extended for signed types, zero-extended for unsigned ones), so
 * equal values always have equal bits.
 */
#ifndef EC_VM_VALUE_H
#define EC_VM_VALUE_H

#include <stdint.h>

typedef union ec_Value {
    int64_t  i;
    uint64_t u;
    double   f64;
    float    f32;
    void    *ref;
} ec_Value;

/* Value kinds: operand bytes that specialize generic opcodes. */
typedef enum ec_Kind {
    K_I8, K_I16, K_I32, K_I64,
    K_U8, K_U16, K_U32, K_U64,
    K_F32, K_F64,
    K_BOOL, K_CHAR,
    K_STR, /* ec_String *, NULL = "" */
    K_REF  /* other heap references (identity) */
} ec_Kind;

static inline int ec_kind_is_signed(int k) {
    return k <= K_I64;
}
static inline int ec_kind_is_int(int k) {
    return k <= K_U64;
}
static inline int ec_kind_is_float(int k) {
    return k == K_F32 || k == K_F64;
}

/* Layout entries describe each slot of a composite value (zero values,
 * member-wise equality, and later the collector's slot maps). */
typedef enum ec_LayoutKind {
    LK_INT,  /* integers, bool, char: compare bits */
    LK_F32,
    LK_F64,
    LK_STR,
    LK_DYN,  /* dynamic array reference; aux = element size in slots */
    LK_ENUM  /* enum; aux = zero value (int32 bits) */
} ec_LayoutKind;

typedef struct ec_LayoutSlot {
    uint32_t kind;
    uint32_t aux;
} ec_LayoutSlot;

typedef struct ec_Layout {
    uint32_t       nslots;
    ec_LayoutSlot *slots;
} ec_Layout;

#endif /* EC_VM_VALUE_H */
