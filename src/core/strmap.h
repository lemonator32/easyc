/*
 * strmap.h - open-addressing hash map from byte strings to pointers.
 *
 * Keys are not copied: they must outlive the map (in practice they live in
 * a module arena). Entries cannot be removed.
 */
#ifndef EC_CORE_STRMAP_H
#define EC_CORE_STRMAP_H

#include "core/alloc.h"

#include <stddef.h>
#include <stdint.h>

typedef struct ec_StrMapEntry {
    const char *key; /* NULL marks an empty slot */
    size_t      len;
    uint32_t    hash;
    void       *value;
} ec_StrMapEntry;

typedef struct ec_StrMap {
    ec_Alloc       *A;
    ec_StrMapEntry *items;
    size_t          cap; /* 0 or a power of two */
    size_t          count;
} ec_StrMap;

void  ec_strmap_init(ec_StrMap *m, ec_Alloc *A);
void  ec_strmap_free(ec_StrMap *m);
void *ec_strmap_get(const ec_StrMap *m, const char *key, size_t len);

/* Returns 0 if inserted, 1 if the key already exists (its value is left
 * unchanged), or -1 if memory ran out. */
int ec_strmap_add(ec_StrMap *m, const char *key, size_t len, void *value);

#endif /* EC_CORE_STRMAP_H */
