/*
 * ckd.h - overflow-checked integer arithmetic.
 *
 * Every function stores the (wrapped) result in *r and returns true if the
 * mathematically exact result did not fit, following the C23 ckd_* convention.
 * GCC/Clang use builtins; everything else uses the portable versions, which are
 * always defined so they can be tested on every platform.
 */
#ifndef EC_CORE_CKD_H
#define EC_CORE_CKD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__) || defined(__clang__)
#  define EC_CKD_HAVE_BUILTINS 1
#else
#  define EC_CKD_HAVE_BUILTINS 0
#endif

/* ---- portable implementations ------------------------------------------ */

static inline bool ec_ckd_add_size_portable(size_t *r, size_t a, size_t b) {
    *r = a + b;
    return *r < a;
}

static inline bool ec_ckd_mul_size_portable(size_t *r, size_t a, size_t b) {
    *r = a * b;
    return a != 0 && *r / a != b;
}

static inline bool ec_ckd_add_i64_portable(int64_t *r, int64_t a, int64_t b) {
    bool ovf = (b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b);
    *r = (int64_t)((uint64_t)a + (uint64_t)b);
    return ovf;
}

static inline bool ec_ckd_sub_i64_portable(int64_t *r, int64_t a, int64_t b) {
    bool ovf = (b < 0 && a > INT64_MAX + b) || (b > 0 && a < INT64_MIN + b);
    *r = (int64_t)((uint64_t)a - (uint64_t)b);
    return ovf;
}

static inline bool ec_ckd_mul_i64_portable(int64_t *r, int64_t a, int64_t b) {
    bool ovf;
    if (a > 0) {
        ovf = (b > 0) ? (a > INT64_MAX / b) : (b < INT64_MIN / a);
    } else if (a < 0) {
        ovf = (b > 0) ? (a < INT64_MIN / b) : (b != 0 && b < INT64_MAX / a);
    } else {
        ovf = false;
    }
    *r = (int64_t)((uint64_t)a * (uint64_t)b);
    return ovf;
}

static inline bool ec_ckd_mul_u64_portable(uint64_t *r, uint64_t a, uint64_t b) {
    *r = a * b;
    return a != 0 && *r / a != b;
}

/* ---- dispatching wrappers ---------------------------------------------- */

static inline bool ec_ckd_mul_u64(uint64_t *r, uint64_t a, uint64_t b) {
#if EC_CKD_HAVE_BUILTINS
    return __builtin_mul_overflow(a, b, r);
#else
    return ec_ckd_mul_u64_portable(r, a, b);
#endif
}

static inline bool ec_ckd_add_size(size_t *r, size_t a, size_t b) {
#if EC_CKD_HAVE_BUILTINS
    return __builtin_add_overflow(a, b, r);
#else
    return ec_ckd_add_size_portable(r, a, b);
#endif
}

static inline bool ec_ckd_mul_size(size_t *r, size_t a, size_t b) {
#if EC_CKD_HAVE_BUILTINS
    return __builtin_mul_overflow(a, b, r);
#else
    return ec_ckd_mul_size_portable(r, a, b);
#endif
}

static inline bool ec_ckd_add_i64(int64_t *r, int64_t a, int64_t b) {
#if EC_CKD_HAVE_BUILTINS
    return __builtin_add_overflow(a, b, r);
#else
    return ec_ckd_add_i64_portable(r, a, b);
#endif
}

static inline bool ec_ckd_sub_i64(int64_t *r, int64_t a, int64_t b) {
#if EC_CKD_HAVE_BUILTINS
    return __builtin_sub_overflow(a, b, r);
#else
    return ec_ckd_sub_i64_portable(r, a, b);
#endif
}

static inline bool ec_ckd_mul_i64(int64_t *r, int64_t a, int64_t b) {
#if EC_CKD_HAVE_BUILTINS
    return __builtin_mul_overflow(a, b, r);
#else
    return ec_ckd_mul_i64_portable(r, a, b);
#endif
}

#endif /* EC_CORE_CKD_H */
