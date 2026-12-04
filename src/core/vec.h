/*
 * vec.h - growable arrays on top of ec_Alloc.
 *
 *   EC_VEC(int) v = {0};
 *   EC_VEC_PUSH(A, &v, 42, &err);   // on failure: *err = 1, v unchanged
 *   EC_VEC_FREE(A, &v);
 */
#ifndef EC_CORE_VEC_H
#define EC_CORE_VEC_H

#include "core/alloc.h"

#include <stddef.h>

#define EC_VEC(T) struct { T *items; size_t count, cap; }

/* Grow `items` (capacity *cap elements of elem bytes) to hold at least `need`.
 * Returns the new array, or `items` unchanged with *err = 1 on failure. */
void *ec_vec_grow(ec_Alloc *A, void *items, size_t *cap, size_t need, size_t elem, int *err);

#define EC_VEC_RESERVE(A, v, n, errp)                                                     \
    do {                                                                                  \
        if ((n) > (v)->cap)                                                               \
            (v)->items = ec_vec_grow((A), (v)->items, &(v)->cap, (n), sizeof *(v)->items, \
                                     (errp));                                             \
    } while (0)

#define EC_VEC_PUSH(A, v, x, errp)                              \
    do {                                                        \
        EC_VEC_RESERVE(A, v, (v)->count + 1, errp);             \
        if ((v)->count < (v)->cap) (v)->items[(v)->count++] = (x); \
    } while (0)

#define EC_VEC_FREE(A, v)                                                  \
    do {                                                                   \
        ec_mem_free((A), (v)->items, (v)->cap * sizeof *(v)->items);       \
        (v)->items = NULL;                                                 \
        (v)->count = (v)->cap = 0;                                         \
    } while (0)

#endif /* EC_CORE_VEC_H */
