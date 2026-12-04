/*
 * xsig.h - exchange signatures: how a function's parameters and result cross
 * between C and EasyC (natives registered by the host, ec_call, function
 * values passed to the host).
 *
 *   sig  := type '(' type* ')'
 *   type := 'v'                       void (results only)
 *         | 'b' 'c' 's'               bool, char, string
 *         | 'a' 'h' 'i' 'l'           int8, int16, int, long
 *         | 'y' 't' 'u' 'U'           byte, uint16, uint, ulong
 *         | 'f' 'd'                   float, double
 *         | 'T' n '.'                 host struct number n (ec_register_type), by value
 *         | 'P' n '.' | 'Q' n '.'     pointer to host struct n (Q: to const)
 *         | 'H' n '.'                 handle of host type n (`File *`)
 *         | 'F' sig                   function pointer
 *
 * Two exchangeable types are the same type exactly when their codes are equal.
 */
#ifndef EC_COMPILE_XSIG_H
#define EC_COMPILE_XSIG_H

#include "core/alloc.h"
#include "sema/types.h"

#include <stddef.h>
#include <stdint.h>

typedef struct ec_XType {
    char        k;        /* the letter */
    uint32_t    tid;      /* T P Q H: host type number */
    const char *fsig;     /* F: the function's signature (not NUL-terminated) */
    size_t      fsig_len;
} ec_XType;

/* The exchange signature of a function with result `ret` and the given
 * parameters, as a NUL-terminated string allocated from A (free it with
 * ec_mem_free_str). Returns NULL if some type cannot cross (*oom = 0) or on
 * out of memory (*oom = 1). */
char *ec_xsig_build(ec_Alloc *A, const ec_Type *ret, ec_Type *const *params, size_t n,
                    int *oom);

/* Read one type at *p and advance past it. Returns 0, or -1 if malformed. */
int ec_xsig_next(const char **p, ec_XType *out);

/* Split a signature: its result type, and a pointer to its first parameter
 * (iterate with ec_xsig_next until ')'). Returns the parameter count, or -1. */
int ec_xsig_split(const char *sig, size_t len, ec_XType *ret, const char **params);

#endif /* EC_COMPILE_XSIG_H */
