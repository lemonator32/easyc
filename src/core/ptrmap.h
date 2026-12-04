/*
 * ptrmap.h - open-addressing hash map from pointers (usually interned
 * strings) to pointers.
 */
#ifndef EC_CORE_PTRMAP_H
#define EC_CORE_PTRMAP_H

#include "core/alloc.h"

#include <stddef.h>

typedef struct ec_PtrMap {
    ec_Alloc    *A;
    const void **keys;
    void       **vals;
    size_t       cap, count;
} ec_PtrMap;

void  ec_ptrmap_init(ec_PtrMap *M, ec_Alloc *A);
void  ec_ptrmap_free(ec_PtrMap *M);
void *ec_ptrmap_get(const ec_PtrMap *M, const void *key);
/* Inserts or replaces. Returns 0, or -1 on OOM. */
int   ec_ptrmap_put(ec_PtrMap *M, const void *key, void *val);

#endif /* EC_CORE_PTRMAP_H */
