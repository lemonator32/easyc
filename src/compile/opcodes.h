/*
 * opcodes.h - bytecode instruction set.
 *
 * Code is an array of int32 words: an opcode followed by its operands.
 * Register operands are slot indices relative to the frame base. `k`
 * operands are ec_Kind values. A register operand of -1 means "none" where
 * documented (offset registers).
 *
 * X(name, operand count)  -- operands
 */
#ifndef EC_COMPILE_OPCODES_H
#define EC_COMPILE_OPCODES_H

#define EC_OPCODES(X)                                                                      \
    X(NOP, 0)                                                                              \
    X(MOV, 2)      /* d s */                                                               \
    X(MOVN, 3)     /* d s n: copy n slots */                                               \
    X(LOADI, 3)    /* d lo hi: 64-bit immediate */                                         \
    X(LOADS, 2)    /* d str: constant string */                                            \
    X(ZERO, 2)     /* d n */                                                               \
    X(ZINIT, 2)    /* d layout: zero value of a composite that needs initialization */     \
    X(GLD, 3)      /* d g n */                                                             \
    X(GST, 3)      /* g s n */                                                             \
    X(LDGOBJ, 3)   /* d mod name: d <- the globals object of gmods[mod] (name: for errors) */ \
    X(INIT, 0)     /* start of a module's global initializers (after its defaults) */      \
    X(DEFSET, 3)   /* g s n: store a struct member default; it is ready (spec 3.8.1) */    \
    X(LDDEF, 5)    /* d mod g n name: d <- default at global g of gmods[mod] (-1: own) */  \
    X(LDF, 4)      /* d base offr n: d <- frame[base + R[offr]] */                         \
    X(STF, 4)      /* base offr s n */                                                     \
    X(LDG, 4)      /* d g offr n */                                                        \
    X(STG, 4)      /* g offr s n */                                                        \
    X(LDH, 5)      /* d obj cofs offr n: d <- dyn(obj)->data[cofs + R[offr]] (offr -1: 0) */ \
    X(STH, 5)      /* obj cofs offr s n */                                                 \
    X(IDX, 6)      /* offr idx len esz sgn acc: bounds-check, offr (+)= idx*esz */         \
    X(DIDX, 5)     /* offr obj idx esz sgn: bounds-check against the dynamic array */      \
    X(ADD, 4) X(SUB, 4) X(MUL, 4) X(DIV, 4) X(MOD, 4) /* d a b k (checked) */              \
    X(WADD, 4) X(WSUB, 4) X(WMUL, 4)                  /* d a b k (wrapping) */             \
    X(BAND, 4) X(BOR, 4) X(BXOR, 4)                   /* d a b k */                        \
    X(SHL, 5) X(SHR, 5)                               /* d a b k countkind */              \
    X(NEG, 3) X(BNOT, 3)                              /* d a k */                          \
    X(NOT, 2)                                         /* d a */                            \
    X(EQ, 4) X(NE, 4) X(LT, 4) X(LE, 4) X(GT, 4) X(GE, 4) /* d a b k */                    \
    X(EQN, 4) X(NEN, 4) /* d a b layout: member-wise struct comparison */                  \
    X(CONV, 4)     /* d s from to: checked conversion between kinds */                    \
    X(TOENUM, 3)   /* d s enum: check an int32 is a member of the enum */                  \
    X(JMP, 1)      /* target */                                                            \
    X(JT, 2) X(JF, 2) /* r target */                                                       \
    X(CALL, 2)     /* func base: call fref[func] */                                        \
    X(RET, 2)      /* s n */                                                               \
    X(TRAP, 1)     /* str: throw an internal error */                                      \
    X(CONCAT, 3)   /* d a b */                                                             \
    X(SLEN, 2)     /* d s */                                                               \
    X(SIDX, 4)     /* d s idx flags: flags 1 = idx is signed, 2 = s is Bytes (errors) */  \
    X(SUBSTR, 5)   /* d s lo hi bytes: signed 64-bit bounds; bytes: s is Bytes (errors) */ \
    X(SNEXT, 4)    /* c s pos target: decode next code point or jump when done */          \
    X(NEWDYN, 2)   /* d lay: empty dynamic array; lay = element layout */                  \
    X(DLEN, 2)     /* d obj */                                                             \
    X(APUSH, 2)    /* obj s */                                                             \
    X(APOP, 2)     /* d obj */                                                             \
    X(AINS, 4)     /* obj idx sgn s */                                                     \
    X(AREM, 3)     /* obj idx sgn */                                                       \
    X(ACLR, 1)     /* obj */                                                               \
    X(PRINT, 3)    /* fmt base nargs */                                                    \
    X(TOSTR, 3)    /* d s k */                                                             \
    X(ASSERT, 3)   /* c msg hasmsg */                                                      \
    X(MKPTR, 4)    /* d objr base offr: pointer {R[objr] (-1: globals), base + R[offr]} */ \
    X(NEWBOX, 2)   /* d lay: new heap object holding one zero value of layout lay */      \
    X(NEWARR, 4)   /* d lay n sgn: slice over n new zero-valued elements */                \
    X(ANEW, 5)     /* d lay a n sgn: from the arena R[a]: pointer (n -1) or slice of R[n] */ \
    X(SIDXS, 5)    /* offr s idx esz sgn: bounds-check slice s; offr = s.off + idx*esz */  \
    X(SUBSL, 4)    /* d lo hi esz: narrow slice d to [lo:hi] (signed regs, -1 = absent) */ \
    X(DSLICE, 2)   /* d obj: slice over a whole dynamic array */                           \
    X(LOADF, 2)    /* d func: function pointer to fref[func] */                            \
    X(CALLI, 2)    /* f base: call through the function pointer in R[f] */                \
    X(THROW, 1)    /* r: raise the error value R[r..r+2] */                                \
    X(NATIVE, 3)   /* fn base d: library function; args at base, result at d (-1 none) */  \
    X(HCALL, 3)    /* fn base d: host function (ec_register_native), like NATIVE */        \
    X(COPY, 3)     /* d s esz: copy slice s into slice d */                                \
    X(TOBYTES, 3)  /* d s img: d <- the bytes of the value at s (cimages[img]) */          \
    X(FROMBYTES, 4) /* d b p img: decode Bytes R[b] into *R[p]; d <- whether it was valid */ \
    X(FMT, 4)      /* d fmt base nargs: format into a new string */                        \
    X(SBFMT, 4)    /* p fmt base nargs: append formatted text to the StringBuilder *p */   \
    X(ABS, 3)      /* d a k (checked) */                                                   \
    X(MIN, 4) X(MAX, 4) /* d a b k */                                                       \
    X(SHOW, 3)     /* d base desc: "TYPE\nVALUE" of the value at base (vm/show.c) */  \
    /* Fused and immediate forms (the compiler emits them for common cases): */          \
    X(JCMP, 6)     /* cmp a b k neg target: jump if (a cmp b) != neg; cmp is EQ..GE */    \
    X(JCMPI, 6)    /* cmp a imm k neg target: as JCMP, b an int32 immediate (int kinds) */ \
    X(ADDI, 4) X(SUBI, 4) /* d a imm k: checked d = a +/- imm (signed int kinds) */      \
    /* Maps (docs/DEFERRED_FEATURES.md); k is the key register: */                       \
    X(MLEN, 2)     /* d m */                                                               \
    X(MREF, 3)     /* d m k: d, d+1 <- entries object, value offset (throws if missing) */ \
    X(MPUT, 3)     /* m k v: insert or replace the value (R[v..]) of the key */            \
    X(MHAS, 3)     /* d m k */                                                             \
    X(MGET, 4)     /* d m k p: copy the value to *R[p..p+1] if present; d <- present */    \
    X(MREM, 3)     /* d m k: remove; d <- was present */                                   \
    X(MCLR, 1)     /* m */                                                                 \
    X(MITER, 2)    /* it m: start a loop: it <- version, it+1 <- 0 */                      \
    X(MNEXT, 4)    /* k m it target: next key, or jump when done (throws if keys changed) */

typedef enum ec_Op {
#define X(name, n) OP_##name,
    EC_OPCODES(X)
#undef X
    OP__COUNT
} ec_Op;

extern const unsigned char ec_op_nargs[OP__COUNT];
extern const char *const   ec_op_names[OP__COUNT];

#endif /* EC_COMPILE_OPCODES_H */
